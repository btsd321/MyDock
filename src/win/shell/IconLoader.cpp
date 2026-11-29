/**
 * @file   IconLoader.cpp
 * @brief  图标解析与缓存的实现。
 *
 * @details
 * 解析顺序见头文件说明。缓存命中直接返回，避免每次重绘都访问 shell；
 * 这对 dock 这种每帧都要绘制图标的窗口是必需的。
 *
 * 启动台条目（`ItemClass::Launchpad`）没有对应的 shell 图标，也没有打包素材：
 * 这里用 QPainter 自绘一个 3×3 圆角方块网格，白色 85% 不透明，画在透明背景的
 * 固定边长位图上再包成 QIcon。绘制只发生一次（QIcon 结果进 m_cache），
 * 之后各尺寸的缩放由 QIcon::pixmap 完成，paintEvent 仍然只贴缓存。
 *
 * @note `.lnk` 不能直接交给 QFileIconProvider：它取到的快捷方式图标带箭头；而且
 *       `SHGetFileInfo` 对快捷方式无论是否传 `SHGFI_ADDOVERLAYS` 都会叠加快捷方式箭头
 *       （Raymond Chen 的说明）。本文件对 `.lnk` 走 win::shellIconWithoutOverlays()——用
 *       `SHGFI_SYSICONINDEX` 取系统图像列表与索引，再用 `ImageList_GetIcon` 取基础图像，
 *       拿到的才是目标应用的原始图标；其余文件（exe / 文件夹）维持 QFileIconProvider，
 *       计算机 / 回收站 / 开始菜单 / 终端改用内置玻璃砖，也不再随回收站空满换图。
 *
 * @warning 不要在 paintEvent 中创建新的 QFileIconProvider，构造过程会加载 shell 图像列表。
 */
#include <QColor>
#include <QFileInfo>
#include <QImageReader>
#include <QLoggingCategory>
#include <QPainter>

#include "core/ItemClassTraits.hpp"
#include "win/shell/IconLoader.hpp"
#include "win/shell/ShellIcons.hpp"
#include "win/shell/Shortcut.hpp"

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcIconLoader, "mydock.win.iconloader")

namespace
{
/// 旧配置里保存的是 :/icons/tabler/*.svg，素材已迁到 :/icons/ui/。
QString normalizeLegacyIconPath(QString path)
{
    if (path.startsWith(QStringLiteral(":/icons/tabler/")))
    {
        path.replace(QStringLiteral(":/icons/tabler/"), QStringLiteral(":/icons/ui/"));
    }
    return path;
}

/// 内置 PNG 图标解码失败时退回指定兜底图标，避免条目空白。
QIcon tileIcon(const QString& path, const QString& fallback)
{
    const QIcon icon(path);
    if (!icon.pixmap(32).isNull())
    {
        return icon;
    }
    qCWarning(lcIconLoader) << "内置图标无法解码" << path;
    return QIcon(fallback);
}
}  // namespace

IconLoader::IconRequest IconLoader::requestOf(const core::DockItem& item, QRgb tint)
{
    IconRequest request;
    request.target = item.target;
    request.iconPath = normalizeLegacyIconPath(item.iconPath);
    request.itemClass = item.itemClass;
    request.tint = tint;
    return request;
}

QIcon IconLoader::icon(const core::DockItem& item, QRgb tint)
{
    return iconFor(requestOf(item, tint));
}

QIcon IconLoader::icon(const QString& target, const QString& iconPath, core::ItemClass itemClass,
                       QRgb tint)
{
    IconRequest request;
    request.target = target;
    request.iconPath = normalizeLegacyIconPath(iconPath);
    request.itemClass = itemClass;
    request.tint = tint;
    return iconFor(request);
}

QIcon IconLoader::iconFor(const IconRequest& request)
{
    const QString key = cacheKey(request);
    const auto found = m_cache.constFind(key);
    if (found != m_cache.constEnd())
    {
        return found.value();
    }

    const QIcon resolved = resolve(request);
    m_cache.insert(key, resolved);
    return resolved;
}

QPixmap IconLoader::pixmap(const core::DockItem& item, qint32 logicalSize, qreal devicePixelRatio,
                           QRgb tint)
{
    return pixmapFor(requestOf(item, tint), logicalSize, devicePixelRatio);
}

QPixmap IconLoader::pixmap(const QString& target, const QString& iconPath, qint32 logicalSize,
                           qreal devicePixelRatio, core::ItemClass itemClass, QRgb tint)
{
    IconRequest request;
    request.target = target;
    request.iconPath = normalizeLegacyIconPath(iconPath);
    request.itemClass = itemClass;
    request.tint = tint;
    return pixmapFor(request, logicalSize, devicePixelRatio);
}

QPixmap IconLoader::pixmapFor(const IconRequest& request, qint32 logicalSize,
                              qreal devicePixelRatio)
{
    if (logicalSize <= 0 || devicePixelRatio <= 0.0)
    {
        return {};
    }

    // 键与生成都用同一个取整后的像素比：否则落在同一档位的两个像素比会共用一张
    // 按另一个值生成的位图，deviceIndependentSize 与请求尺寸不符
    const qreal bucketDpr = static_cast<qreal>(qRound(devicePixelRatio * 100.0)) / 100.0;
    const QString key = pixmapKey(request, logicalSize, bucketDpr);
    const auto found = m_pixmapCache.constFind(key);
    if (found != m_pixmapCache.constEnd())
    {
        return found.value();
    }

    const QIcon source = iconFor(request);
    QPixmap result;
    if (!source.isNull())
    {
        const qint32 physical = qRound(static_cast<qreal>(logicalSize) * bucketDpr);
        result = source.pixmap(QSize(logicalSize, logicalSize), bucketDpr);
        // QIcon::pixmap 不会放大小于目标的源图；与 QIcon::paint 一致，补一次平滑缩放到目标尺寸
        if (!result.isNull() && (result.width() != physical || result.height() != physical))
        {
            result =
                result.scaled(physical, physical, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        result.setDevicePixelRatio(bucketDpr);
    }
    // 只缓存成功结果：空位图表示图标无法解析（target 不存在、shell 失败），
    // 不缓存以便下次条目可用时重试，空位图查找本身开销极低
    if (result.isNull())
    {
        return result;
    }
    m_pixmapCache.insert(key, result);
    return result;
}

QString IconLoader::pixmapKey(const IconRequest& request, qint32 logicalSize,
                              qreal devicePixelRatio) const
{
    // 必须用多参数 arg 一次替换：target / iconPath 可能含 %1 等字面量，
    // 链式 arg 会把后续参数替换进已插入的路径文本，导致不同条目撞键。
    // 像素比按百分之一取整入键：同一屏幕上像素比固定，取整不会产生多余档位
    return QStringLiteral("%1|%2|%3")
        .arg(cacheKey(request), QString::number(logicalSize),
             QString::number(qRound(devicePixelRatio * 100.0)));
}

void IconLoader::clearPixmapCache()
{
    m_pixmapCache.clear();
}

void IconLoader::clear()
{
    m_cache.clear();
    m_pixmapCache.clear();
}

namespace
{
/**
 * @brief 把 内置矢量图标光栅化并染成指定描边色。
 * @param path 资源路径（:/icons/ui/*.svg）。
 * @param tint 描边色（ARGB）；0 表示保留原色。
 * @return 染色后的图标；解码失败返回空图标。
 * @note 线性图标的 SVG 用 currentColor，Qt 解析成黑色：深色 dock 上必须先染色再画。
 */
QIcon lineIcon(const QString& path, QRgb tint)
{
    const QIcon source(path);
    // 256px：覆盖 96px 图标在 200% 缩放下的 192 物理像素，避免细线条被放大糊掉
    const QPixmap base = source.pixmap(256);
    if (base.isNull())
    {
        return {};
    }
    // tint == 0 说明调用方没给皮肤文字色：退回中性浅色，而不是让 currentColor 变黑
    const QColor stroke = (tint == 0) ? QColor(0xF2, 0xF2, 0xF6) : QColor::fromRgba(tint);
    QPixmap tinted = base;
    QPainter painter(&tinted);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(tinted.rect(), stroke);
    painter.end();
    return QIcon(tinted);
}
}  // namespace
QIcon IconLoader::resolve(const IconRequest& request) const
{
    QIcon icon;
    // 三段依次尝试：每段返回「是否已给出结论」，空图标也算结论（分隔线就是有结论但没图标）
    if (resolveCustomIcon(request, &icon) || resolveBuiltinIcon(request, &icon) ||
        resolveFileIcon(request, &icon))
    {
        return icon;
    }
    // 其余 URI 类条目（itemClass 为空的旧配置）：没有文件可查，用系统计算机图标兜底
    return m_provider.icon(QFileIconProvider::Computer);
}

bool IconLoader::resolveCustomIcon(const IconRequest& request, QIcon* icon) const
{
    Q_ASSERT(icon != nullptr);
    if (request.iconPath.isEmpty())
    {
        return false;
    }
    const QFileInfo custom(request.iconPath);
    if (!custom.exists() || !custom.isFile())
    {
        return false;
    }
    // 只嗅探格式，不解像素：QIcon(path).pixmap() 会真解码一次，后面 pixmapFor()
    // 还要按目标尺寸再解一次
    const QImageReader reader(request.iconPath);
    if (reader.canRead() && !reader.format().isEmpty())
    {
        // 应用中心添加的图标是内置 SVG：按皮肤文字色染色后才看得见
        if (custom.suffix().compare(QStringLiteral("svg"), Qt::CaseInsensitive) == 0 &&
            request.iconPath.startsWith(QStringLiteral(":/icons/ui/")))
        {
            *icon = lineIcon(request.iconPath, request.tint);
            return true;
        }
        *icon = QIcon(request.iconPath);
        return true;
    }
    // 非图片（exe / dll / lnk）或坏图：按文件向 shell 要图标，
    // 拿不到再让后面两段兜底，避免「自定义路径存在但解不出来」时整项空白
    QIcon asFile;
    if (isShortcutPath(request.iconPath))
    {
        // 用户把 .lnk 当自定义图标时也不能带箭头：QFileIconProvider 取到的快捷方式图标带箭头
        asFile = shellIconWithoutOverlays(custom.absoluteFilePath());
        if (asFile.isNull())
        {
            qCWarning(lcIconLoader)
                << "快捷方式自定义图标解析失败，退回 QFileIconProvider（会带箭头）"
                << request.iconPath;
        }
    }
    if (asFile.isNull())
    {
        asFile = m_provider.icon(custom);
    }
    if (asFile.pixmap(32).isNull())
    {
        return false;
    }
    *icon = asFile;
    return true;
}

bool IconLoader::resolveBuiltinIcon(const IconRequest& request, QIcon* icon) const
{
    Q_ASSERT(icon != nullptr);
    // 1. 小部件入口：图标由条目自身的 iconPath 决定（应用中心写入的是内置资源路径）
    if (request.itemClass == core::ItemClass::Widget)
    {
        if (request.iconPath.endsWith(QStringLiteral(".png")))
        {
            *icon = QIcon(request.iconPath);
            return true;
        }
        if (request.iconPath.startsWith(QStringLiteral(":/icons/ui/")))
        {
            *icon = lineIcon(request.iconPath, request.tint);
            return true;
        }
        *icon = tileIcon(QStringLiteral(":/icons/app/widgets.png"),
                         QStringLiteral(":/icons/app/widgets.png"));
        return true;
    }

    // 2. 开始菜单按 itemClass 判定（target 恒为空）；计算机 / 回收站 / 终端按 target 判定，
    //    旧配置里 itemClass 可能为空，只按 target 才能命中
    const QString targetLower = request.target.toLower();
    if (request.itemClass == core::ItemClass::StartMenu)
    {
        *icon = tileIcon(QStringLiteral(":/icons/app/start-menu.png"),
                         QStringLiteral(":/icons/app/start-menu.png"));
        return true;
    }
    if (targetLower.startsWith(QStringLiteral("shell:mycomputerfolder")))
    {
        *icon = tileIcon(QStringLiteral(":/icons/app/computer.png"),
                         QStringLiteral(":/icons/app/computer.png"));
        return true;
    }
    if (targetLower.startsWith(QStringLiteral("shell:recyclebinfolder")))
    {
        *icon = tileIcon(QStringLiteral(":/icons/app/trash.png"),
                         QStringLiteral(":/icons/app/trash.png"));
        return true;
    }
    // 按基名全量比较：子串会误伤 mycmd.exe；带参数的目标先取第一段
    const QString baseName = QFileInfo(targetLower.section(QLatin1Char(' '), 0, 0)).fileName();
    if (baseName == QStringLiteral("cmd.exe") || baseName == QStringLiteral("powershell.exe") ||
        baseName == QStringLiteral("pwsh.exe") || baseName == QStringLiteral("wt.exe"))
    {
        *icon = tileIcon(QStringLiteral(":/icons/app/terminal.png"),
                         QStringLiteral(":/icons/app/terminal.png"));
        return true;
    }

    // 3. Windows 设置的 URI 没有专属 shell 图标（会退成通用文件图标），直接给齿轮
    if (request.itemClass == core::ItemClass::Url &&
        request.target.startsWith(QStringLiteral("ms-settings:"), Qt::CaseInsensitive))
    {
        *icon = tileIcon(QStringLiteral(":/icons/app/settings.png"),
                         QStringLiteral(":/icons/app/settings.png"));
        return true;
    }

    // 4. 语义类型有专属图标：来源由能力表决定，新增类型只改 core/ItemClassTraits
    switch (core::traitsOf(request.itemClass).icon)
    {
        case core::ItemIconKind::LaunchPadGrid:
            *icon = tileIcon(QStringLiteral(":/icons/app/launchpad.png"),
                             QStringLiteral(":/icons/app/launchpad.png"));
            return true;
        case core::ItemIconKind::RecycleBin:
            // 与其它条目同一套玻璃砖风格；空 / 满状态由条目文案与运行点表达
            *icon = tileIcon(QStringLiteral(":/icons/app/trash.png"),
                             QStringLiteral(":/icons/app/trash.png"));
            return true;
        case core::ItemIconKind::PowerFallback:
            // 系统 Computer 图标看起来像「我的电脑」，与电源语义不符：改用内置电源图标
            *icon = tileIcon(QStringLiteral(":/icons/app/power.png"),
                             QStringLiteral(":/icons/app/power.png"));
            return true;
        case core::ItemIconKind::Divider:
            // 分隔线不绘制图标；绘制侧按同一能力表跳过，这里命中但给空图标
            *icon = QIcon();
            return true;
        case core::ItemIconKind::Shell:
            break;
    }
    return false;
}

bool IconLoader::resolveFileIcon(const IconRequest& request, QIcon* icon) const
{
    Q_ASSERT(icon != nullptr);
    if (request.target.isEmpty())
    {
        return false;
    }
    const QFileInfo target(request.target);
    if (!target.exists())
    {
        return false;
    }
    if (isShortcutPath(request.target))
    {
        // .lnk 优先走不带叠加图标的路径：目标应用（或快捷方式自定义）图标，不带箭头；
        // 取不到时退回 QFileIconProvider 兜底，至少不会让条目空白
        const QIcon shortcut = shellIconWithoutOverlays(target.absoluteFilePath());
        if (!shortcut.isNull())
        {
            *icon = shortcut;
            return true;
        }
        qCWarning(lcIconLoader) << "快捷方式图标解析失败，退回 QFileIconProvider（会带箭头）"
                                << request.target;
    }
    *icon = m_provider.icon(target);
    return true;
}

QString IconLoader::cacheKey(const IconRequest& request) const
{
    // 回收站已统一为玻璃砖，图标不再随空 / 满变化，缓存键里不再带帧状态
    // 单次多参数 arg：target / iconPath 可能含 %1 等字面量，链式 arg 会替换进已插入的路径
    // 染色也进键：同一图标按浅色 / 深色描边各缓存一份
    return QStringLiteral("%1|%2|%3|%4")
        .arg(QString::number(static_cast<qint32>(request.itemClass)), request.target,
             request.iconPath, QString::number(request.tint));
}
}  // namespace my_dock::win
