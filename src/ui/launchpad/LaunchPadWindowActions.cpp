/**
 * @file   LaunchPadWindowActions.cpp
 * @brief  启动台的右键菜单、批量编辑角标，以及「打开 / 定位 / 删除」动作。
 *
 * @details
 * `LaunchPadWindow.cpp` 已经承担壁纸、布局、分页与图标预热，再把菜单与角标塞进去会超过
 * 单文件的职责（见 [docs/cpp-typle.md]），因此按职责拆出本文件：
 * - 空白处与图标上两套右键菜单的构建（配色与图标复用 `MenuTheme` / `MenuActionIcons`）；
 * - 批量编辑模式的进入 / 退出、角标几何、角标绘制与命中测试；
 * - 「打开」「打开文件位置」「图标设置」「删除图标」四个动作。
 *
 * 三条约定：
 * - 窗口不弹任何确认框：「删除图标」「图标设置」只发信号，弹窗与落盘由上层决定；
 * - 绘制路径只做几何计算与 QPainter 图元，不解析图标、不拼字符串、不碰文件系统
 *   （角标是简单图形而不是字符，见 paintBadge()）；
 * - 批量编辑态下角标优先于图标本体命中：点在角标上绝不会触发启动（见 activateBadgeAt()）。
 *
 * @note 本文件只通过 `launcher::LaunchPadSource` 接口取数据，不依赖具体数据层实现；
 *       所有菜单项都是直接动作，没有子菜单（因此不需要给子菜单逐个补窗口属性）。
 * @note 菜单的图标要染色：内置图标是黑色描边，深色皮肤面板上不染色等于看不见，
 *       统一走 `MenuActionIcons::menuIcon(action, menuTextColor(skin))`。
 */
#include <QAction>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileInfo>
#include <QIcon>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QProcess>
#include <QStringList>
#include <QUrl>
#include <memory>
#include <utility>

#include "core/PathText.hpp"
#include "ui/common/MenuActionIcons.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"

namespace my_dock::ui
{
namespace
{
/// 删除角标（✕）的底色：偏红的实心圆角按钮。
constexpr qint32 kDeleteBadgeR = 216;
constexpr qint32 kDeleteBadgeG = 68;
constexpr qint32 kDeleteBadgeB = 60;
/// 编辑角标（✎）的底色：蓝灰，与红色删除按钮区分开。
constexpr qint32 kEditBadgeR = 96;
constexpr qint32 kEditBadgeG = 118;
constexpr qint32 kEditBadgeB = 148;
/// 角标底色的 Alpha：再叠上皮肤透明度后仍要压得住壁纸。
constexpr qint32 kBadgeAlpha = 235;
/// 角标字形（✕/✎）的 Alpha。
constexpr qint32 kBadgeGlyphAlpha = 240;

/**
 * @brief 判断启动目标是不是可以「在资源管理器里定位」的本地路径。
 * @param target 条目启动目标。
 * @return 是本地绝对路径（盘符或 UNC）返回 true；URI（http / steam / mailto 等）返回 false。
 * @note 判据与 `activateEntry()` 打开目标时用的同一套（QFileInfo::isAbsolute），
 *       这样「打开的」和「定位的」不会出现一个能用一个不能用的偏差。
 */
bool isLocalTarget(const QString& target)
{
    return !target.isEmpty() && QFileInfo(target).isAbsolute();
}

/**
 * @brief 在资源管理器里定位并选中一个本地文件。
 * @param target 本地绝对路径；调用前先用 isLocalTarget() 判断过。
 * @note 用 `explorer.exe /select,<path>`：它会打开父目录并选中该文件，比只打开目录更准。
 *       目标不存在时资源管理器只会停在「文档」目录，属于系统行为，这里不额外报错。
 * @note 不等待进程结束（`startDetached`）：资源管理器是常驻进程，等它退出会挂住 GUI。
 */
void revealInExplorer(const QString& target)
{
    if (!isLocalTarget(target))
    {
        return;
    }
    const QString nativePath = core::toUserPath(QFileInfo(target).absoluteFilePath());
    if (!QProcess::startDetached(QStringLiteral("explorer.exe"),
                                 QStringList{QStringLiteral("/select,"), nativePath}))
    {
        qCWarning(lcLaunchpad) << "reveal failed:" << nativePath;
    }
}

/**
 * @brief 取菜单动作图标并染成当前皮肤的文字色。
 * @param skin 当前皮肤。
 * @param action 菜单动作。
 * @param dpr 目标像素比（菜单显示在哪块屏就用哪块屏）。
 * @return 可解码的图标；运行环境缺 SVG 插件时返回空图标，QMenu 会自动退化成纯文字项。
 */
QIcon menuActionIcon(const render::SkinSpec& skin, MenuAction action, qreal dpr)
{
    return menuIcon(action, menuTextColor(skin), dpr);
}

/**
 * @brief 画一个批量编辑角标（圆角底座 + ✕ 或 ✎ 字形）。
 * @param painter 绘制上下文。
 * @param rect 角标矩形（窗口坐标）。
 * @param deleteBadge true 画删除角标（✕，红）；false 画编辑角标（✎，蓝灰）。
 * @param skin 当前皮肤，只取透明度做统一折算。
 * @note 字形用 QPainter 图元绘制而不是 drawText：绘制路径里不能有字符串构造，
 *       而且字符在不同字体下的基线不可控，小尺寸下会糊。
 */
void paintBadge(QPainter& painter, const QRect& rect, bool deleteBadge,
                const render::SkinSpec& skin)
{
    if (rect.isEmpty())
    {
        return;
    }

    QColor base = deleteBadge ? QColor(kDeleteBadgeR, kDeleteBadgeG, kDeleteBadgeB)
                              : QColor(kEditBadgeR, kEditBadgeG, kEditBadgeB);
    base.setAlpha(kBadgeAlpha);

    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setBrush(render::blendedOpacity(base, skin.opacity));
    // 小圆角：半径取边长的 40%，视觉上是「圆角方块」而不是正圆
    const qreal radius = static_cast<qreal>(rect.width()) * 0.4;
    painter.drawRoundedRect(QRectF(rect), radius, radius);

    // 字形：白色描边线条，线宽随角标缩放（18px 角标约 2.5px，32px 约 4.5px）
    QPen glyphPen(QColor(255, 255, 255, kBadgeGlyphAlpha));
    glyphPen.setWidthF(qMax<qreal>(1.5, static_cast<qreal>(rect.width()) * 0.14));
    glyphPen.setCapStyle(Qt::RoundCap);
    painter.setPen(glyphPen);

    // 字形区按角标内缩 30%，四周留出与底座边缘的呼吸空间
    const QRectF glyph(QRectF(rect).adjusted(
        static_cast<qreal>(rect.width()) * 0.3, static_cast<qreal>(rect.width()) * 0.3,
        -static_cast<qreal>(rect.width()) * 0.3, -static_cast<qreal>(rect.width()) * 0.3));
    if (deleteBadge)
    {
        // ✕：两条对角线
        painter.drawLine(glyph.topLeft(), glyph.bottomRight());
        painter.drawLine(glyph.bottomLeft(), glyph.topRight());
    }
    else
    {
        // ✎：一条对角线当笔身，左下角补一小段短线当笔尖，小尺寸下也能和 ✕ 区分
        painter.drawLine(glyph.bottomLeft(), glyph.topRight());
        painter.drawLine(glyph.bottomLeft(),
                         QPointF(glyph.left() + glyph.width() * 0.55, glyph.bottom()));
    }
    painter.restore();
}
}  // namespace

void LaunchPadWindow::contextMenuEvent(QContextMenuEvent* event)
{
    const qsizetype index = indexAt(event->pos());
    // 菜单是独立弹窗：exec() 期间鼠标离开本窗口，先把悬停高亮清掉，避免菜单背后留一格高亮
    const std::unique_ptr<QMenu> menu(createContextMenu(index));
    menu->exec(event->globalPos());
    // 菜单是独立弹窗：它关闭时那次点击的按下/松开可能被系统转投到本窗口的空白处，
    // 被当成「点空白关闭启动台」。菜单收起后短暂忽略空白单击，
    // 否则点「设置面板 / 批量编辑 / 添加图标」会把启动台一起关掉
    // 菜单关闭时那次点击的按下/松开可能被系统转投到本窗口空白处，从而被当成「点空白关闭」。
    // exec() 期间菜单持有鼠标抓取，转投事件只会在这里之后到达，所以从这里开始计时
    m_blankClickGuard.restart();
    m_blankClickSuppressMs = kBlankClickSuppressAfterMenuMs;
}

QMenu* LaunchPadWindow::createContextMenu(qsizetype globalIndex)
{
    // 空白处弹菜单视为「结束批量编辑」：用户点了空白处就是要收工，角标随之消失。
    // 放在这里而不是 contextMenuEvent 里，测试就可以直接用 createContextMenuForTesting(-1)
    // 覆盖这条规则，不必真的 exec() 一个会阻塞事件循环的菜单
    const bool blankArea = globalIndex < 0 || globalIndex >= m_filtered.size();
    if (blankArea)
    {
        setBatchEditing(false);
    }

    auto* menu = new QMenu(this);
    // 圆角 + 半透明面板要求弹出窗口无边框 + 分层窗口，与 DockWindow 的处理一致：
    // 缺这两个标志时 Windows 会用窗口底色填满圆角，alpha 也不参与合成
    menu->setWindowFlags(menu->windowFlags() | Qt::FramelessWindowHint |
                         Qt::NoDropShadowWindowHint);
    menu->setAttribute(Qt::WA_TranslucentBackground);
    menu->setStyleSheet(menuStyleSheet(m_skin));
    menu->setMinimumWidth(menuMinimumWidth());

    if (blankArea)
    {
        buildBlankMenu(*menu);
    }
    else
    {
        buildEntryMenu(*menu, globalIndex);
    }
    return menu;
}

void LaunchPadWindow::buildBlankMenu(QMenu& menu)
{
    const qreal dpr = devicePixelRatioF();

    QAction* settingsAction =
        menu.addAction(menuActionIcon(m_skin, MenuAction::DockSettings, dpr), tr("设置面板"));
    connect(settingsAction, &QAction::triggered, this,
            [this]()
            {
                emit settingsRequested();
            });

    // 批量编辑没有语义合适的现成图标，按「没有合适图标时只留文字」处理
    QAction* batchAction = menu.addAction(tr("批量编辑"));
    connect(batchAction, &QAction::triggered, this,
            [this]()
            {
                setBatchEditing(!m_batchEditing);
            });

    // 「添加图标」直接发信号：具体弹文件选择还是应用中心由上层决定，窗口层不猜
    QAction* addAction =
        menu.addAction(menuActionIcon(m_skin, MenuAction::AddIcon, dpr), tr("添加图标"));
    connect(addAction, &QAction::triggered, this,
            [this]()
            {
                emit addIconRequested();
            });
}

void LaunchPadWindow::buildEntryMenu(QMenu& menu, qsizetype globalIndex)
{
    const qreal dpr = devicePixelRatioF();
    // 按值复制条目：菜单 exec() 期间条目列表可能被上层换掉（刷新索引、删除条目），
    // 捕获全局下标会在回调时越界，捕获副本则始终指向用户右键的那一条
    const launcher::LaunchEntry entry = m_filtered.at(globalIndex);

    QAction* openAction = menu.addAction(menuActionIcon(m_skin, MenuAction::Open, dpr), tr("打开"));
    connect(openAction, &QAction::triggered, this,
            [this, entry]()
            {
                launchEntry(entry);
            });

    // 「打开文件位置」只对本地路径有意义：URI 条目（http / steam / mailto）置灰而不是隐藏，
    // 用户能看出「这一项存在但用不了」
    QAction* revealAction = menu.addAction(tr("打开文件位置"));
    revealAction->setEnabled(isLocalTarget(entry.target));
    connect(revealAction, &QAction::triggered, this,
            [entry]()
            {
                revealInExplorer(entry.target);
            });

    QAction* iconSettingsAction =
        menu.addAction(menuActionIcon(m_skin, MenuAction::IconSettings, dpr), tr("图标设置"));
    connect(iconSettingsAction, &QAction::triggered, this,
            [this, entry]()
            {
                emit iconSettingsRequested(entry);
            });

    menu.addSeparator();

    // 删除只发信号：确认框由上层弹（窗口层弹框会在启动台全屏窗口上多一层焦点问题）
    QAction* deleteAction =
        menu.addAction(menuActionIcon(m_skin, MenuAction::DeleteIcon, dpr), tr("删除图标"));
    connect(deleteAction, &QAction::triggered, this,
            [this, entry]()
            {
                emit entryDeleteRequested(entry);
            });
}

void LaunchPadWindow::setBatchEditing(bool enabled)
{
    if (m_batchEditing == enabled)
    {
        return;
    }
    m_batchEditing = enabled;
    // 角标区域是新增的命中区，切换时先清掉悬停高亮，避免旧高亮留在已消失的角标旁边
    m_hoverIndex = -1;
    update();
    qCDebug(lcLaunchpad) << "batch editing" << enabled;
}

qint32 LaunchPadWindow::badgeExtent() const
{
    // 角标边长随图标缩放（22%），并夹在 [18, 32]：图标小到 24px 时按钮仍可点，
    // 图标大到 200px 时按钮不会跟着变成一块膏药
    const qint32 iconSize = renderIconExtent();
    return qBound<qint32>(
        kBadgeMinSize,
        qRound(static_cast<qreal>(iconSize) * static_cast<qreal>(kBadgeScalePercent) / 100.0),
        kBadgeMaxSize);
}

QRect LaunchPadWindow::entryIconRect(qsizetype pageLocalIndex) const
{
    // 走 drawnCellRect 而不是 flowCellRect：拖动 / 让位时图标要跟着格子一起平移
    const QRect cell = drawnCellRect(pageLocalIndex);
    if (cell.isEmpty())
    {
        return {};
    }
    const qint32 iconSize = renderIconExtent();
    // 图标在槽位的「图标区」里居中（图标区 = 槽位去掉名称行）：水平、竖直都居中
    const qint32 labelExtent = this->labelExtent();
    const qint32 iconAreaHeight = qMax(iconSize, cell.height() - labelExtent);
    return QRect(cell.x() + (cell.width() - iconSize) / 2,
                 cell.y() + (iconAreaHeight - iconSize) / 2, iconSize, iconSize);
}

QRect LaunchPadWindow::badgeRect(qsizetype pageLocalIndex, BadgeKind kind) const
{
    if (kind == BadgeKind::None)
    {
        return {};
    }
    const QRect icon = entryIconRect(pageLocalIndex);
    if (icon.isEmpty())
    {
        return {};
    }

    const qint32 badge = badgeExtent();
    // 从图标右上角向内缩：内缩量取角标的 1/5（至少 2px），让按钮不压住图标轮廓
    const qint32 inset = qMax<qint32>(2, badge / 5);
    const qint32 x = icon.right() + 1 - badge - inset;
    // 两个角标上下排列：删除在上、编辑在下
    const qint32 y =
        kind == BadgeKind::Delete ? icon.top() + inset : icon.top() + inset + badge + kBadgeGap;
    return QRect(x, y, badge, badge);
}

void LaunchPadWindow::drawBadges(QPainter& painter, qsizetype pageLocalIndex)
{
    if (!m_batchEditing)
    {
        return;
    }
    const QRect deleteRect = badgeRect(pageLocalIndex, BadgeKind::Delete);
    const QRect editRect = badgeRect(pageLocalIndex, BadgeKind::Edit);
    // 角标属于格子的一部分：由 drawCell() 在网格裁剪的绘制上下文里调用，
    // 因此角标随格子一起绘制 / 一起裁剪，不会浮在原地
    paintBadge(painter, deleteRect, true, m_skin);
    paintBadge(painter, editRect, false, m_skin);
}

LaunchPadWindow::BadgeHit LaunchPadWindow::badgeAt(const QPoint& position) const
{
    if (!m_batchEditing)
    {
        return {};
    }
    if (!m_gridArea.contains(position))
    {
        return {};
    }

    // 单页布局：条目下标即页内下标，不需要「页起点 + 页内下标」的换算
    const qsizetype count = m_filtered.size();
    for (qsizetype local = 0; local < count; ++local)
    {
        if (badgeRect(local, BadgeKind::Delete).contains(position))
        {
            return {local, BadgeKind::Delete};
        }
        if (badgeRect(local, BadgeKind::Edit).contains(position))
        {
            return {local, BadgeKind::Edit};
        }
    }
    return {};
}

bool LaunchPadWindow::activateBadgeAt(const QPoint& position)
{
    const BadgeHit hit = badgeAt(position);
    if (hit.globalIndex < 0 || hit.globalIndex >= m_filtered.size() || hit.kind == BadgeKind::None)
    {
        return false;
    }

    // 命中角标就只发信号：不启动条目、不关窗口，用户还能继续批量删下一张
    const launcher::LaunchEntry entry = m_filtered.at(hit.globalIndex);
    if (hit.kind == BadgeKind::Delete)
    {
        emit entryDeleteRequested(entry);
    }
    else
    {
        emit iconSettingsRequested(entry);
    }
    return true;
}

void LaunchPadWindow::launchEntry(const launcher::LaunchEntry& entry)
{
    // 先记录启动次数再打开：即使打开失败，也保留用户的操作意图用于「常用优先」排序
    if (m_source != nullptr)
    {
        m_source->recordLaunch(entry.id);
    }

    // 本地绝对路径用 fromLocalFile（走 shell 的默认打开方式），URI 原样交给 QUrl
    const QFileInfo info(entry.target);
    const QUrl url =
        info.isAbsolute() ? QUrl::fromLocalFile(info.absoluteFilePath()) : QUrl(entry.target);
    qCInfo(lcLaunchpad) << "launch" << entry.name << url.toString();
    if (!QDesktopServices::openUrl(url))
    {
        qCWarning(lcLaunchpad) << "launch failed:" << url.toString();
    }

    // 通知上层「这一条被启动了」：窗口已经调用过数据源 recordLaunch()，
    // 接收方只需要刷新统计或常用排序，不要再累加一次计数
    emit entryLaunched(entry);

    // 启动后收起窗口；关闭路径不结束进程（见 LaunchPadWindow::closeEvent 注释）
    close();
}

#if defined(MYDOCK_TESTING)
QPoint LaunchPadWindow::blankAreaPoint() const
{
    // 网格整体在可用区居中，条目不满一页时左上角一定是空白；
    // 先试这个点，命中不到（极端布局：网格铺满）再按 8px 步长扫描整个网格区
    const QPoint preferred = m_gridArea.topLeft() + QPoint(2, 2);
    const auto isEmptyAt = [this](const QPoint& candidate)
    {
        return indexAt(candidate) < 0 && badgeAt(candidate).globalIndex < 0;
    };
    if (m_gridArea.contains(preferred) && isEmptyAt(preferred))
    {
        return preferred;
    }

    for (qint32 y = m_gridArea.top(); y <= m_gridArea.bottom(); y += 8)
    {
        for (qint32 x = m_gridArea.left(); x <= m_gridArea.right(); x += 8)
        {
            const QPoint candidate(x, y);
            if (isEmptyAt(candidate))
            {
                return candidate;
            }
        }
    }
    return m_gridArea.center();
}

namespace
{
/**
 * @brief 测试用内存数据源：把注入的条目列表当作全量索引。
 *
 * @details 窗口层只认 `launcher::LaunchPadSource` 接口，因此用例可以完全不碰真实数据层
 *          （不做开始菜单扫描、不写配置文件）就把条目塞进窗口。
 * @note 只在定义了 MYDOCK_TESTING 的测试目标里编译；生产目标没有该宏。
 */
class StubLaunchPadSource final : public launcher::LaunchPadSource
{
public:
    /**
     * @brief 替换全量条目。
     * @param entries 新条目列表。
     */
    void setEntries(const QList<launcher::LaunchEntry>& entries)
    {
        m_entries = entries;
    }

    QList<launcher::LaunchEntry> entries() const override
    {
        return m_entries;
    }

    QList<launcher::LaunchEntry> filter(const QString& query) const override
    {
        const QString keyword = query.trimmed();
        if (keyword.isEmpty())
        {
            return m_entries;
        }
        QList<launcher::LaunchEntry> matched;
        for (const launcher::LaunchEntry& entry : m_entries)
        {
            if (entry.name.contains(keyword, Qt::CaseInsensitive))
            {
                matched.append(entry);
            }
        }
        return matched;
    }

    const launcher::LaunchPadSettings& settings() const override
    {
        return m_settings;
    }

    /**
     * @brief 替换外观设置（用例改背景 / 放置区域后调用 refresh() 生效）。
     * @param settings 新设置。
     */
    void setSettings(const launcher::LaunchPadSettings& settings)
    {
        m_settings = settings;
    }

    void recordLaunch(const QString& id) override
    {
        m_launchedIds.append(id);
    }

private:
    launcher::LaunchPadSettings m_settings;  ///< 外观设置（默认图标 72、放置区域 80%）
    QList<launcher::LaunchEntry> m_entries;  ///< 注入的条目
    QStringList m_launchedIds;               ///< recordLaunch 依次记录的条目 id
};
}  // namespace

void LaunchPadWindow::setEntriesForTesting(const QList<launcher::LaunchEntry>& entries)
{
    if (m_testSource == nullptr)
    {
        m_testSource = std::make_unique<StubLaunchPadSource>();
    }
    static_cast<StubLaunchPadSource*>(m_testSource.get())->setEntries(entries);
    setSource(m_testSource.get());
}

void LaunchPadWindow::setSettingsForTesting(const launcher::LaunchPadSettings& settings)
{
    // 只改假数据源里的设置、不主动刷新：用例自己决定何时调 refresh()，
    // 才能断言「设置变化后刷新会重绘背景 / 重算版面」这条路径。
    // 若调用方还没注入条目，这里补建 stub 并立即绑定；已经绑定了别的数据源时
    // 明确拒绝，避免把真实模型 / 用例自己的 FakeSource 替换成一个空 stub、把条目丢掉
    if (m_source != nullptr && m_source != m_testSource.get())
    {
        qCWarning(lcLaunchpad)
            << "setSettingsForTesting ignored: window is bound to another source";
        return;
    }
    if (m_testSource == nullptr)
    {
        m_testSource = std::make_unique<StubLaunchPadSource>();
    }
    static_cast<StubLaunchPadSource*>(m_testSource.get())->setSettings(settings);
    if (m_source == nullptr)
    {
        setSource(m_testSource.get());
    }
}

bool LaunchPadWindow::isBatchEditing() const
{
    return m_batchEditing;
}

QMenu* LaunchPadWindow::createContextMenuForTesting(qsizetype globalIndex)
{
    return createContextMenu(globalIndex);
}

qsizetype LaunchPadWindow::hitTestForTesting(const QPoint& position) const
{
    return indexAt(position);
}

QPoint LaunchPadWindow::cellCenterForTesting(qsizetype pageLocalIndex) const
{
    return flowCellRect(pageLocalIndex).center();
}

QPoint LaunchPadWindow::badgeCenterForTesting(qsizetype globalIndex, bool editBadge) const
{
    return badgeRectForTesting(globalIndex, editBadge).center();
}

QRect LaunchPadWindow::badgeRectForTesting(qsizetype globalIndex, bool editBadge) const
{
    // 单页布局：全局下标就是页内下标
    const qsizetype local = globalIndex;
    if (local < 0)
    {
        return {};
    }
    return badgeRect(local, editBadge ? BadgeKind::Edit : BadgeKind::Delete);
}

QPoint LaunchPadWindow::blankPointForTesting() const
{
    return blankAreaPoint();
}
#endif  // MYDOCK_TESTING
}  // namespace my_dock::ui
