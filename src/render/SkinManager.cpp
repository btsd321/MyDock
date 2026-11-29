/**
 * @file   SkinManager.cpp
 * @brief  当前皮肤持有者的实现：加载、覆盖叠加、目录监视与去抖热加载。
 *
 * @details
 * apply() 分两步：先让 SkinLoader 解析出「皮肤自带值」，再用归一化后的用户覆盖
 * 覆盖掉 cornerRadius 与 opacity（docs/skin-format.md §2 的叠加规则），最后与当前
 * 结果逐字段比较，只有真的变了才发 skinChanged()，避免右键调透明度时反复重绘。
 *
 * 热加载：构造时把用户皮肤根目录、各皮肤目录（一层）与每个皮肤的 skin.json 挂进
 * QFileSystemWatcher；任一变化只启动一次 300 ms 单次定时器，到点后**重算监视点**再
 * 重新加载当前皮肤。重算这一步是必需的：QFileSystemWatcher 不跟踪新建/删除的路径，
 * 删除皮肤目录后旧路径会静默失效，只靠一次 addPath 无法覆盖「用户新建一套皮肤」的场景。
 *
 * @note
 * - 为什么还要监视 skin.json 文件本身：Windows 上监视目录只跟踪子项增删
 *   （Qt 用 FindFirstChangeNotification + FILE_NOTIFY_CHANGE_DIR_NAME / FILE_NAME），
 *   改已有文件的内容不会产生通知；监视文件时 Qt 才会追加 FILE_NOTIFY_CHANGE_LAST_WRITE。
 *   编辑器用「原子替换」方式保存时旧文件会被换掉（旧句柄随之失效），因此每次重载
 *   都要重新挂一遍监视点。
 * - 本文件不出现 QWidget，也不做任何阻塞式 IO 等待；全部工作都在调用方线程同步完成
 *   （皮肤读取是几十 KB 的 JSON，量级与读一次配置相同）。
 * - 日志 category 独立于数据层的 `mydock.skin`：那个由 SkinLoader.cpp 定义，这里用
 *   `mydock.skinmanager`，避免同名 category 重复定义。
 * - 用户皮肤目录不存在属于首次运行的正常情况，只记 debug 日志。
 *
 * @warning 不要在这里引入 QWidget 或 Win32：SkinManager 必须能在无 GUI 单测里构造。
 */

#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QStringList>
#include <QtGlobal>
#include <utility>

#include "render/Skin.hpp"
#include "render/SkinLoader.hpp"
#include "render/SkinManager.hpp"

Q_LOGGING_CATEGORY(lcSkinManager, "mydock.skinmanager")

namespace my_dock::render
{
namespace
{
/// 圆角覆盖的下限（0 合法，负值表示跟随皮肤）。
constexpr qint32 kMinCornerRadius = 0;
/// 圆角覆盖的上限，与 docs/skin-format.md §3 的 cornerRadius 取值范围一致。
constexpr qint32 kMaxCornerRadius = 48;
/// 透明度覆盖的下限（0 表示全透明，合法）。
constexpr qint32 kMinOpacity = 0;
/// 透明度覆盖的上限，与 docs/skin-format.md §2 的 opacity 取值范围一致。
constexpr qint32 kMaxOpacity = 100;
/// 覆盖值的哨兵：-1 表示「跟随皮肤自带值」，与 DockSettings 的默认值一致。
constexpr qint32 kNoOverride = -1;
/// 皮肤文件变化后的去抖间隔：一次保存往往连发多条变更通知。
constexpr qint32 kReloadDebounceMs = 300;

/**
 * @brief 比较单个方向的三段背景是否一致。
 * @param lhs 左值。
 * @param rhs 右值。
 * @return 四段字段完全相同返回 true。
 */
bool backgroundEquals(const SkinBackground& lhs, const SkinBackground& rhs)
{
    return lhs.left == rhs.left && lhs.middle == rhs.middle && lhs.right == rhs.right &&
           lhs.fill == rhs.fill;
}

/**
 * @brief 比较四个方向的三段背景集合是否一致。
 * @param lhs 左值。
 * @param rhs 右值。
 * @return 四个方向都一致返回 true。
 */
bool backgroundsEqual(const SkinBackgrounds& lhs, const SkinBackgrounds& rhs)
{
    return backgroundEquals(lhs.bottom, rhs.bottom) && backgroundEquals(lhs.top, rhs.top) &&
           backgroundEquals(lhs.left, rhs.left) && backgroundEquals(lhs.right, rhs.right);
}

/**
 * @brief 比较尺寸与间距是否一致。
 * @param lhs 左值。
 * @param rhs 右值。
 * @return 八个字段都相同返回 true。
 */
bool metricsEqual(const SkinMetrics& lhs, const SkinMetrics& rhs)
{
    return lhs.mainAxisPadding == rhs.mainAxisPadding &&
           lhs.crossAxisPadding == rhs.crossAxisPadding && lhs.iconSpacing == rhs.iconSpacing &&
           lhs.cornerRadius == rhs.cornerRadius && lhs.borderWidth == rhs.borderWidth &&
           lhs.hoverInset == rhs.hoverInset && lhs.hoverRadius == rhs.hoverRadius &&
           lhs.separatorInset == rhs.separatorInset;
}

/**
 * @brief 比较各状态颜色是否一致。
 * @param lhs 左值。
 * @param rhs 右值。
 * @return 全部颜色（含 Alpha）都相同返回 true。
 */
bool colorsEqual(const SkinColors& lhs, const SkinColors& rhs)
{
    return lhs.background == rhs.background && lhs.border == rhs.border && lhs.hover == rhs.hover &&
           lhs.separator == rhs.separator && lhs.text == rhs.text && lhs.textDim == rhs.textDim &&
           lhs.panelBackground == rhs.panelBackground && lhs.panelBorder == rhs.panelBorder &&
           lhs.selection == rhs.selection && lhs.placeholder == rhs.placeholder &&
           lhs.label == rhs.label && lhs.labelShadow == rhs.labelShadow &&
           lhs.emptyText == rhs.emptyText && lhs.pageDot == rhs.pageDot &&
           lhs.pageDotActive == rhs.pageDotActive &&
           lhs.wallpaperFallbackTop == rhs.wallpaperFallbackTop &&
           lhs.wallpaperFallbackBottom == rhs.wallpaperFallbackBottom;
}

/**
 * @brief 比较运行点样式是否一致。
 * @param lhs 左值。
 * @param rhs 右值。
 * @return 五个字段都相同返回 true。
 */
bool runDotEquals(const SkinRunDot& lhs, const SkinRunDot& rhs)
{
    return lhs.kind == rhs.kind && lhs.color == rhs.color && lhs.image == rhs.image &&
           lhs.size == rhs.size && lhs.offset == rhs.offset;
}

/**
 * @brief 判断两份皮肤在「会影响绘制结果」的字段上是否完全一致。
 * @param lhs 左值。
 * @param rhs 右值。
 * @return 全部字段一致返回 true；任一字段不同都需要重绘。
 * @note 窗口层只有 skinChanged() 一个刷新入口，因此这里必须逐字段比较到底，
 *       不能只看 id：热加载改一个颜色也要通知出去。
 */
bool specEquals(const SkinSpec& lhs, const SkinSpec& rhs)
{
    return lhs.id == rhs.id && lhs.displayName == rhs.displayName && lhs.opacity == rhs.opacity &&
           lhs.backdrop == rhs.backdrop && metricsEqual(lhs.metrics, rhs.metrics) &&
           backgroundsEqual(lhs.backgrounds, rhs.backgrounds) &&
           colorsEqual(lhs.colors, rhs.colors) && runDotEquals(lhs.runDot, rhs.runDot);
}

/**
 * @brief 把覆盖值归一化：负数保留为「跟随皮肤」，非负值截断到合法区间。
 * @param value 调用方传入的覆盖值。
 * @param minimum 合法下限（含）。
 * @param maximum 合法上限（含）。
 * @return 归一化后的覆盖值，仍以 -1 表示跟随皮肤。
 */
qint32 normalizeOverride(qint32 value, qint32 minimum, qint32 maximum)
{
    if (value < 0)
    {
        return kNoOverride;
    }
    return qBound(minimum, value, maximum);
}
}  // namespace

SkinManager::SkinManager(QObject* parent) : QObject(parent)
{
    // 起步状态用代码内置的 Default：即使首次运行没有任何皮肤目录，dock 也能画出来
    m_skin = SkinLoader::defaultSpec();
    m_currentId = m_skin.id;

    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(kReloadDebounceMs);
    connect(&m_reloadTimer, &QTimer::timeout, this, &SkinManager::onReloadTimeout);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this,
            &SkinManager::onWatchedPathChanged);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &SkinManager::onWatchedPathChanged);

    refreshWatchedPaths();
    qCDebug(lcSkinManager) << "皮肤管理器就绪，监视路径数:" << m_watcher.directories().size();
}

SkinManager::~SkinManager() = default;

void SkinManager::apply(const QString& id, qint32 cornerRadius, qint32 opacity)
{
    // 先重挂监视点：用户可能刚把一套新皮肤放进目录，此时才第一次调用 apply()
    refreshWatchedPaths();
    applyInternal(id, cornerRadius, opacity);
}

const SkinSpec& SkinManager::skin() const
{
    return m_skin;
}

QString SkinManager::currentId() const
{
    return m_currentId;
}

QList<SkinInfo> SkinManager::availableSkins() const
{
    if (m_availableSkinsDirty)
    {
        m_availableSkins = SkinLoader::availableSkins();
        m_availableSkinsDirty = false;
    }
    return m_availableSkins;
}

QString SkinManager::lastError() const
{
    return m_lastError;
}

void SkinManager::applyInternal(const QString& id, qint32 cornerRadius, qint32 opacity)
{
    m_userOverrideRadius = normalizeOverride(cornerRadius, kMinCornerRadius, kMaxCornerRadius);
    m_userOverrideOpacity = normalizeOverride(opacity, kMinOpacity, kMaxOpacity);

    // 空标识与「找不到 / 解析失败」同路：SkinLoader::load 会返回 Default 并写好原因
    QString error;
    SkinSpec next = SkinLoader::load(id, &error);
    m_lastError = error;
    if (!error.isEmpty())
    {
        qCWarning(lcSkinManager) << "皮肤加载失败，退回默认皮肤:" << id << error;
    }

    // 叠加用户覆盖：只有非负覆盖才动皮肤自带值，其余保持皮肤原样
    if (m_userOverrideRadius >= 0)
    {
        next.metrics.cornerRadius = m_userOverrideRadius;
    }
    if (m_userOverrideOpacity >= 0)
    {
        next.opacity = m_userOverrideOpacity;
    }

    m_requestedId = id;
    m_currentId = next.id;
    if (specEquals(m_skin, next))
    {
        // 结果没变：不发信号，窗口层不需要重绘
        qCDebug(lcSkinManager) << "皮肤结果未变化，跳过通知:" << m_currentId;
        return;
    }

    m_skin = next;
    qCInfo(lcSkinManager) << "皮肤已生效:" << m_currentId << "圆角" << m_skin.metrics.cornerRadius
                          << "透明度" << m_skin.opacity;
    emit skinChanged();
}

void SkinManager::refreshWatchedPaths()
{
    const QString root = SkinLoader::userSkinDirectory();
    QStringList wanted;
    if (QDir(root).exists())
    {
        wanted.append(root);
        // 每个皮肤目录单独监视：QFileSystemWatcher 不递归，只看根目录收不到皮肤目录的增删
        const QFileInfoList entries = QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QFileInfo& entry : entries)
        {
            wanted.append(QDir::cleanPath(entry.absoluteFilePath()));
            // Windows 上「监视目录」只跟踪子项增删（FILE_NOTIFY_CHANGE_DIR_NAME /
            // FILE_NOTIFY_CHANGE_FILE_NAME），改已有文件的内容不会通知；只有把
            // skin.json 本身加进监视（Qt 会追加 FILE_NOTIFY_CHANGE_LAST_WRITE）才能
            // 收到用户保存配置的通知。
            const QFileInfo manifest(entry.absoluteFilePath() + QStringLiteral("/skin.json"));
            if (manifest.isFile())
            {
                wanted.append(QDir::cleanPath(manifest.absoluteFilePath()));
            }
        }
    }
    else
    {
        // 首次运行时整条路径都可能不存在（%LOCALAPPDATA%\my_dock\skins 与它的父目录都没有）：
        // 一路向上找最近一个存在的祖先目录来监视，用户之后手动建出 skins 目录仍能收到通知
        // （正常情况，不记 warning）。只看直接父目录会在全新安装上退化成「什么都没监视」。
        QString candidate = QDir::cleanPath(root);
        while (!candidate.isEmpty() && !QDir(candidate).exists())
        {
            const QString parent = QDir::cleanPath(QFileInfo(candidate).absolutePath());
            if (parent.isEmpty() || parent == candidate)
            {
                candidate.clear();
                break;
            }
            candidate = parent;
        }
        if (!candidate.isEmpty())
        {
            wanted.append(candidate);
        }
    }

    // 差集更新：撤掉过期路径、补上新增路径。QFileSystemWatcher 不跟踪新建/删除的路径，
    // 目录增删后必须整组重算，否则新皮肤目录永远收不到变更通知。
    QStringList watched = m_watcher.directories();
    watched.append(m_watcher.files());
    for (const QString& path : watched)
    {
        if (!wanted.contains(path))
        {
            m_watcher.removePath(path);
        }
    }
    for (const QString& path : std::as_const(wanted))
    {
        if (watched.contains(path))
        {
            continue;
        }
        if (!m_watcher.addPath(path))
        {
            qCWarning(lcSkinManager) << "监视路径添加失败，该路径的热加载会失效:" << path;
        }
    }
}

void SkinManager::onWatchedPathChanged()
{
    // 皮肤目录增删会改变可用列表，先标脏；真正的重扫留到去抖之后
    m_availableSkinsDirty = true;
    m_reloadTimer.start();
}

void SkinManager::onReloadTimeout()
{
    // 目录可能刚被新建或删除，先重挂监视点再重载，保证连续编辑也能持续收到通知
    refreshWatchedPaths();
    m_availableSkinsDirty = true;
    // 用「请求的标识」而不是「生效的标识」：皮肤文件写坏时生效标识会退回 default，
    // 若按生效标识重载，用户把文件改回来以后就再也回不到原来那套皮肤了
    applyInternal(m_requestedId.isEmpty() ? m_currentId : m_requestedId, m_userOverrideRadius,
                  m_userOverrideOpacity);
}
}  // namespace my_dock::render
