/**
 * @file   FolderMenu.cpp
 * @brief  FolderMenu 实现：名称药丸式文件夹子菜单、滚动与离开自动关闭。
 *
 * @details
 * 窗口标志与 ThumbnailView 一致：Qt::Tool + Qt::FramelessWindowHint，透明背景，
 * 不出现在任务栏，不抢焦点。图标由 win::IconLoader 提供，与主 dock 共享缓存。
 *
 * 配色分两类，不要混：
 * - **固定色**：名称药丸（深色底 + 白字）与整行悬停高亮是写死的，刻意对齐截图，
 *   保证任何壁纸、任何深浅皮肤下名称都读得出来；
 * - **皮肤色**：分隔线、滚动条、拖入插入线与右键菜单样式表仍取自 SkinSpec。
 *
 * 面板本身**不画底色**：只有「药丸 + 图标」浮在桌面上。为了让药丸之间的空隙也能
 * 吃住点击与悬停，每帧先铺一层 alpha = 1 的隐形底（透明顶层按像素 alpha 做命中测试）。
 *
 * 子列表来自 DockItem::children（非磁盘枚举）：
 *   - 条目类型：App / Url / Folder（文件夹快捷方式，点击打开，不递归展开子菜单）/ Separator。
 *   - 子列表不允许嵌套 MENU（MENU 只在主 dock 层存在）。
 *   - 图标在 loadEntries() 阶段通过 IconLoader 预取，drawEntry() 只做绘制。
 *
 * 布局与交互：
 *   - 每项「名称药丸 + 图标」：名称常驻，图标贴右边缘；上下 dock → 竖排，左右 dock → 横排。
 *   - 一次最多显示 maxVisibleItems 个，超出部分滚轮滚动，右侧/底部有滚动条指示。
 *   - 光标离开「菜单 + 锚点图标 + 主 dock + 中间通道」350ms 后自动关闭；拖入文件期间不关闭。
 *
 * 右键：条目上出「图标设置 / 打开文件位置 / 上移 / 下移 / 删除子条目」，空白处出
 * 「添加子条目…」。菜单只发信号，写 DockModel 的仍然是持有者（DockWindow）。
 *
 * 外部点击关闭：
 *   - openAt() 时在 qApp 上安装事件过滤器，拦截菜单外 MouseButtonPress 事件；
 *   - 锚点图标上的点击不在这里关（那是持有者的开关语义），交给持有者；
 *   - 右键菜单（QMenu）弹出期间的点击不受这条规则影响；
 *   - dismiss() 时移除过滤器。
 */
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QScreen>
#include <QUrl>
#include <QWheelEvent>
#include <algorithm>
#include <memory>
#include <utility>

#include "core/DockItem.hpp"
#include "core/DockSettings.hpp"
#include "core/ItemClassTraits.hpp"
#include "core/LaunchTarget.hpp"
#include "dock/DockLayout.hpp"
#include "render/SkinLoader.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/common/MenuActionIcons.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "win/shell/IconLoader.hpp"

namespace my_dock::ui
{
namespace
{
// 名称药丸的配色：刻意写成固定的深色 + 白字（对齐用户给的截图），不跟皮肤走 ——
// 这样任何壁纸、任何深浅皮肤下名称都读得出来；悬停只把药丸提亮一档
/// @brief 名称药丸的底色（RGBA）。
constexpr qint32 kPillFillR = 18;
constexpr qint32 kPillFillG = 18;
constexpr qint32 kPillFillB = 22;
constexpr qint32 kPillFillAlpha = 216;
/// @brief 悬停时名称药丸的底色（比常态亮一档）。
constexpr qint32 kPillFillHoverR = 34;
constexpr qint32 kPillFillHoverG = 34;
constexpr qint32 kPillFillHoverB = 40;
/// @brief 名称药丸的文字色。
constexpr qint32 kPillTextR = 245;
constexpr qint32 kPillTextG = 245;
constexpr qint32 kPillTextB = 248;
constexpr qint32 kPillTextAlpha = 250;
/// @brief 整行悬停高亮的白色叠加（药丸之间没有面板底，需要一点点击反馈）。
constexpr qint32 kHoverFillR = 255;
constexpr qint32 kHoverFillG = 255;
constexpr qint32 kHoverFillB = 255;
constexpr qint32 kHoverFillAlpha = 26;
}  // namespace

FolderMenu::FolderMenu(win::IconLoader& iconLoader, QWidget* parent)
    : QWidget(parent), m_iconLoader(iconLoader), m_skin(render::SkinLoader::defaultSpec())
{
    setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_NoSystemBackground);
    setMouseTracking(true);

    // 离开保活区域的轮询：菜单是顶层窗口，光标从菜单移到 dock 图标时会穿过一段
    // 既不属于菜单也不属于 dock 的间隙，只能按屏幕坐标判断，和主 dock 的预览保活同一做法
    m_autoCloseTimer.setInterval(kPollIntervalMs);
    connect(&m_autoCloseTimer, &QTimer::timeout, this, &FolderMenu::pollPointer);

    // 外部文件拖入：与 dock 主体共用同一套判定（只接本地文件、Drop 强制 Copy）。
    // 本类只把路径转交给持有者，配置由 dock 写，两处不会各写一份 dock.json
    m_dropHandler = new UrlDropHandler(this, this);
    connect(m_dropHandler, &UrlDropHandler::dragActiveChanged, this,
            [this](bool active)
            {
                m_dropActive = active;
                if (active)
                {
                    // 拖入期间不显示条目悬停高亮：光标在菜单上但用户正在挑落点
                    m_hoverIndex = -1;
                }
                update();
            });
    connect(m_dropHandler, &UrlDropHandler::pathsDropped, this,
            [this](const QStringList& paths, const QPoint&)
            {
                // 必须排队发射：本槽运行在 UrlDropHandler::eventFilter 的 Drop 分支里，
                // 而 handler 是本窗口的子对象。持有者若在槽里同步销毁菜单（delete），
                // 会在 eventFilter 返回前析构本类与 handler，属于 use-after-free。
                // 与 activate() 里 closeRequested 的口径一致，统一走事件循环下一轮。
                const QStringList pending = paths;
                QMetaObject::invokeMethod(
                    this,
                    [this, pending]()
                    {
                        emit childPathsDropped(pending);
                    },
                    Qt::QueuedConnection);
            });
}

void FolderMenu::refresh(const QList<core::DockChildItem>& children)
{
    if (m_anchorRect.isEmpty() || !isVisible())
    {
        return;
    }
    loadEntries(children);
    if (m_entries.isEmpty())
    {
        // 子项被清空：没有可显示的内容。必须走与 closeRequested 一致的关闭路径，
        // 否则持有者的 m_folderMenu 仍非空，会被误判成「菜单还开着」而一直跳过自动隐藏
        dismiss();
        QMetaObject::invokeMethod(
            this,
            [this]()
            {
                emit closeRequested();
            },
            Qt::QueuedConnection);
        return;
    }
    // 条目集合变了：可见数需要按新内容重新计算（doLayout 内部会夹 firstVisible）
    m_visibleCountCache = 0;
    doLayout(m_anchorRect, m_anchorEdge);
    update();
}

void FolderMenu::setMaxVisibleItems(qint32 count)
{
    const qint32 clamped =
        qBound(core::kMinFolderMenuVisibleItems, count, core::kMaxFolderMenuVisibleItems);
    if (m_maxVisibleItems == clamped)
    {
        return;
    }
    m_maxVisibleItems = clamped;
    if (!isVisible() || m_anchorRect.isEmpty())
    {
        return;
    }
    m_visibleCountCache = 0;
    doLayout(m_anchorRect, m_anchorEdge);
    update();
}

void FolderMenu::setSkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    update();
}

FolderMenu::~FolderMenu()
{
    m_autoCloseTimer.stop();
    QCoreApplication::instance()->removeEventFilter(this);
}

void FolderMenu::openAt(const QList<core::DockChildItem>& children, const QRect& anchorRect,
                        Qt::Edge anchorEdge, const QRect& dockRect)
{
    loadEntries(children);
    if (m_entries.isEmpty())
    {
        dismiss();
        return;
    }
    m_hoverIndex = -1;
    m_firstVisible = 0;
    m_visibleCountCache = 0;
    // 记下锚点：追加子项后 refresh() 要按同一锚点重新定位
    m_anchorRect = anchorRect;
    m_dockRect = dockRect;
    m_anchorEdge = anchorEdge;
    doLayout(anchorRect, anchorEdge);
    QWidget::show();
    QCoreApplication::instance()->installEventFilter(this);
    m_outsideTracking = false;
    m_autoCloseTimer.start();
    // 通知持有者进入「选择状态」：冻结放大、暂不自动隐藏都在它的槽里做
    emit stateChanged(true);
}

void FolderMenu::dismiss()
{
    m_autoCloseTimer.stop();
    QCoreApplication::instance()->removeEventFilter(this);
    // 锚点跟着一起失效：隐藏后再 refresh() 不能凭空把菜单弹回来
    m_anchorRect = QRect();
    m_dockRect = QRect();
    m_innerWidth = 0;
    m_dropActive = false;
    m_outsideTracking = false;
    m_hoverIndex = -1;
    const bool wasVisible = isVisible();
    QWidget::hide();
    // 唯一的「收起」出口：Esc / 点外面 / 离开保活区 / 持有者主动收起都走这里，
    // 因此退出选择状态只需要接这一个信号，不会漏恢复（悬停放大、自动隐藏）
    if (wasVisible)
    {
        emit stateChanged(false);
    }
}

void FolderMenu::loadEntries(const QList<core::DockChildItem>& children)
{
    m_entries.clear();

    qint32 count = 0;
    for (const core::DockChildItem& child : children)
    {
        if (count >= kMaxItems)
        {
            break;
        }
        Entry entry;
        entry.id = child.id;
        entry.name = child.name;
        entry.target = child.target;

        if (child.itemClass == core::ItemClass::Separator)
        {
            entry.isSeparator = true;
            m_entries.append(entry);
            ++count;  // Separator 也计入上限，防止 JSON 中大量分隔线撑高菜单
            continue;
        }

        // 跳过无法激活的子项：合法性由能力表决定（editableChild 排除 Recycle/Power/Launchpad）
        const core::ItemClassTraits childTraits = core::traitsOf(child.itemClass);
        if (!childTraits.editableChild || (childTraits.launchable && child.target.isEmpty()))
        {
            continue;
        }

        // 预取图标：在 loadEntries 阶段完成 IO，drawEntry 只做绘制。
        // 用 IconLoader 的窄重载，避免为了复用缓存伪造一个 DockItem
        entry.icon = m_iconLoader.icon(child.target, child.iconPath, child.itemClass);
        m_entries.append(entry);
        ++count;
    }
}

bool FolderMenu::isHorizontal() const
{
    return m_anchorEdge == Qt::LeftEdge || m_anchorEdge == Qt::RightEdge;
}

qsizetype FolderMenu::visibleCount() const
{
    if (m_visibleCountCache > 0)
    {
        return std::min<qsizetype>(m_entries.size(), m_visibleCountCache);
    }
    return std::min<qsizetype>(m_entries.size(), std::max<qint32>(1, m_maxVisibleItems));
}

qint32 FolderMenu::pillWidth(qsizetype index) const
{
    if (index < 0 || index >= m_entries.size() || m_entries.at(index).isSeparator)
    {
        return 0;
    }
    // 名称再长也只在药丸里显示前 kPillMaxTextWidth 像素，绘制时按同一上限省略
    const qint32 textWidth =
        std::min(fontMetrics().horizontalAdvance(m_entries.at(index).name), kPillMaxTextWidth);
    return textWidth + kPillPadH * 2;
}

QRect FolderMenu::pillRect(qsizetype index) const
{
    const qint32 pill = pillWidth(index);
    if (pill <= 0)
    {
        return {};
    }
    const QRect row = entryRect(index);
    if (row.isEmpty())
    {
        return {};
    }
    // 药丸紧贴图标左侧、间距固定；名字长短只让它向左伸长，
    // 于是竖排时各行药丸右边缘对齐，图标排成一列
    const qint32 pillRight = row.right() + 1 - kIconSize - kPillGap;
    return QRect(pillRight - pill + 1, row.center().y() - kPillHeight / 2, pill, kPillHeight);
}

QRect FolderMenu::iconRect(qsizetype index) const
{
    const QRect row = entryRect(index);
    if (row.isEmpty() || index < 0 || index >= m_entries.size() || m_entries.at(index).isSeparator)
    {
        return {};
    }
    // 贴条目右边缘：竖排时整列对齐（滚动条宽度已经算进内宽，不会压住图标）
    return QRect(row.right() + 1 - kIconSize, row.center().y() - kIconSize / 2, kIconSize,
                 kIconSize);
}

qint32 FolderMenu::contentExtent(qsizetype index) const
{
    if (index < 0 || index >= m_entries.size())
    {
        return 0;
    }
    if (m_entries.at(index).isSeparator)
    {
        return kSeparatorExtent;
    }
    // 一条内容 = 名称药丸 + 间距 + 图标
    return pillWidth(index) + kPillGap + kIconSize;
}

qint32 FolderMenu::cellExtent(qsizetype index) const
{
    if (index < 0 || index >= m_entries.size())
    {
        return 0;
    }
    if (m_entries.at(index).isSeparator)
    {
        return kSeparatorExtent;
    }
    // 竖排时主轴是高度：每行等高，宽度由内宽统一；横排时主轴是宽度，按各自内容长度
    return isHorizontal() ? contentExtent(index) : kRowHeight;
}

void FolderMenu::doLayout(const QRect& anchorRect, Qt::Edge anchorEdge)
{
    const bool horizontal = anchorEdge == Qt::LeftEdge || anchorEdge == Qt::RightEdge;

    // 获取屏幕可用区域：可见条目数要同时被「设置上限」和「屏幕能放下多少」限制，
    // 否则 20 个图标在小屏/高 DPI 上会被裁到屏幕外，而滚轮又滚不到被裁的部分
    const QScreen* screen = QGuiApplication::screenAt(anchorRect.center());
    const QRect avail = screen != nullptr ? screen->availableGeometry()
                                          : QGuiApplication::primaryScreen()->availableGeometry();
    const qint32 budget =
        std::max<qint32>(kRowHeight, (horizontal ? avail.width() : avail.height()) - kPadding * 2);
    const qsizetype requested =
        std::min<qsizetype>(m_entries.size(), std::max<qint32>(1, m_maxVisibleItems));
    // 先按「设置上限」把起点夹回合法区间：条目被删/刷新变少时，旧起点可能已经超过
    // 新的 maxFirst；若直接从旧起点数可见数，会把起点留在越界位置（永远看不到前面的条目）
    m_firstVisible = std::clamp(m_firstVisible, qsizetype(0),
                                std::max<qsizetype>(0, m_entries.size() - requested));

    qsizetype fit = 0;
    qint32 axis = 0;
    for (qsizetype i = m_firstVisible; i < m_entries.size() && fit < requested; ++i)
    {
        const qint32 extent = cellExtent(i);
        if (fit > 0 && axis + extent > budget)
        {
            break;
        }
        axis += extent;
        ++fit;
    }
    if (fit == 0 && !m_entries.isEmpty())
    {
        fit = 1;
    }
    m_visibleCountCache = fit;
    const qsizetype maxFirst = std::max<qsizetype>(0, m_entries.size() - fit);
    m_firstVisible = std::clamp(m_firstVisible, qsizetype(0), maxFirst);

    // 竖排时内宽取「所有条目」的最大内容宽度（不只看可见条目：滚动时宽度不该跳），
    // 横排时内宽是当前可见内容的总长。需要滚动时给右侧滚动条留出宽度——
    // 图标是贴右边缘排的，不留位置 3px 的滚动条会正好压在图标上
    qint32 inner = 0;
    qint32 visibleExtent = 0;
    for (qsizetype i = 0; i < m_entries.size(); ++i)
    {
        inner = std::max(inner, contentExtent(i));
        if (i >= m_firstVisible && i < m_firstVisible + fit)
        {
            visibleExtent += cellExtent(i);
        }
    }
    m_innerWidth = std::max<qint32>(kIconSize, horizontal ? visibleExtent : inner);
    if (!horizontal && m_entries.size() > fit)
    {
        m_innerWidth += kScrollBarWidth + 1;
    }

    const qint32 w = m_innerWidth + kPadding * 2;
    const qint32 h = (horizontal ? kRowHeight : visibleExtent) + kPadding * 2;
    resize(w, h);

    // 按弹出方向定位；交叉轴方向与锚点图标居中对齐
    qint32 x = 0;
    qint32 y = 0;
    // 竖排时子图标要与 dock 上的锚点图标**同列**：图标列贴窗口右边缘（内边距 + 图标），
    // 因此窗口左边 = 锚点中心 - 窗口宽 + 右边距 + 半个图标，图标中心正好落在锚点中心上。
    // 名字长短只改变窗口向左伸出的长度，图标列不动
    const qint32 anchoredX = anchorRect.center().x() - w + kPadding + kIconSize / 2;
    switch (anchorEdge)
    {
        case Qt::TopEdge:
            // 向下弹出
            x = anchoredX;
            y = anchorRect.bottom() + kGap;
            break;
        case Qt::LeftEdge:
            // 向右弹出
            x = anchorRect.right() + kGap;
            y = anchorRect.center().y() - h / 2;
            break;
        case Qt::RightEdge:
            // 向左弹出
            x = anchorRect.left() - w - kGap;
            y = anchorRect.center().y() - h / 2;
            break;
        case Qt::BottomEdge:
        default:
            // 向上弹出（默认：底部 dock）
            x = anchoredX;
            y = anchorRect.top() - h - kGap;
            break;
    }

    // 夹紧到屏幕可用区域：贴边时对齐会让位（宁可偏一点也不能跑到屏幕外）
    x = std::clamp(x, avail.left(), std::max(avail.left(), avail.right() - w + 1));
    y = std::clamp(y, avail.top(), std::max(avail.top(), avail.bottom() - h + 1));
    move(x, y);
}

QRect FolderMenu::entryRect(qsizetype index) const
{
    if (index < m_firstVisible || index >= m_firstVisible + visibleCount() || index < 0 ||
        index >= m_entries.size())
    {
        return {};
    }
    const bool horizontal = isHorizontal();
    qint32 offset = kPadding;
    for (qsizetype i = m_firstVisible; i < index; ++i)
    {
        offset += cellExtent(i);
    }
    const qint32 extent = cellExtent(index);
    // 竖排：每行占满整条内宽（药丸靠左、图标靠右对齐成一列）；横排：按各自内容宽度排开
    return horizontal ? QRect(offset, kPadding, extent, kRowHeight)
                      : QRect(kPadding, offset, m_innerWidth, extent);
}

qsizetype FolderMenu::indexAt(const QPoint& pos) const
{
    const qsizetype end = std::min<qsizetype>(m_entries.size(), m_firstVisible + visibleCount());
    for (qsizetype i = m_firstVisible; i < end; ++i)
    {
        if (entryRect(i).contains(pos))
        {
            return i;
        }
    }
    return -1;
}

void FolderMenu::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);

    // 输入不透明底（必须每帧画、必须铺满整窗）：面板本身不画底色，药丸之间全是 alpha 0，
    // 而 Windows 的透明顶层按像素 alpha 做命中测试 —— 不铺这一层，点在药丸空隙上会直接
    // 漏给桌面，菜单收不到悬停也收不到点击。1 是能保持命中又肉眼不可见的最小值
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.fillRect(rect(), QColor(0, 0, 0, kInputFloorAlpha));
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);

    const qsizetype end = std::min<qsizetype>(m_entries.size(), m_firstVisible + visibleCount());
    for (qsizetype i = m_firstVisible; i < end; ++i)
    {
        drawEntry(p, i);
    }

    // 外部拖入：在列表末尾画插入线（菜单只会把路径追加成最后一个子项）
    if (m_dropActive)
    {
        drawDropLine(p);
    }
    drawScrollBar(p);
}

void FolderMenu::drawDropLine(QPainter& painter) const
{
    QPen pen(render::blendedOpacity(m_skin.colors.selection, m_skin.opacity), 2);
    pen.setStyle(Qt::DashLine);
    pen.setCapStyle(Qt::FlatCap);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    if (isHorizontal())
    {
        const qint32 x = width() - kPadding / 2 - 1;
        painter.drawLine(x, kPadding, x, height() - kPadding);
    }
    else
    {
        const qint32 y = height() - kPadding / 2 - 1;
        painter.drawLine(kPadding, y, width() - kPadding, y);
    }
}

void FolderMenu::drawScrollBar(QPainter& painter) const
{
    const qsizetype total = m_entries.size();
    const qsizetype visible = visibleCount();
    if (total <= visible)
    {
        return;
    }
    // 主轴长度并不相等（分隔线 9px、整行 40px）：thumb 与偏移都必须用真实长度算，
    // 否则包含分隔线时会跳，且偏移用「内容总长」会直接把 thumb 画到窗口外
    qint32 totalExtent = 0;
    qint32 leadingExtent = 0;
    qint32 track = 0;
    for (qsizetype i = 0; i < total; ++i)
    {
        const qint32 extent = cellExtent(i);
        totalExtent += extent;
        if (i < m_firstVisible)
        {
            leadingExtent += extent;
        }
        else if (i < m_firstVisible + visible)
        {
            track += extent;
        }
    }
    if (track <= 0 || totalExtent <= track)
    {
        return;
    }
    const qint32 thumb = std::max<qint32>(12, track * track / totalExtent);
    const qint32 scrollableExtent = totalExtent - track;
    const qint32 offset = scrollableExtent > 0
                              ? static_cast<qint32>(static_cast<qint64>(track - thumb) *
                                                    leadingExtent / scrollableExtent)
                              : 0;

    const QColor color = render::blendedOpacity(m_skin.colors.selection, m_skin.opacity);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    if (isHorizontal())
    {
        const qint32 y = height() - kPadding - kScrollBarWidth;
        painter.drawRoundedRect(QRect(kPadding + offset, y, thumb, kScrollBarWidth),
                                kScrollBarWidth / 2.0, kScrollBarWidth / 2.0);
    }
    else
    {
        const qint32 x = width() - kPadding - kScrollBarWidth;
        painter.drawRoundedRect(QRect(x, kPadding + offset, kScrollBarWidth, thumb),
                                kScrollBarWidth / 2.0, kScrollBarWidth / 2.0);
    }
}

void FolderMenu::drawEntry(QPainter& painter, qsizetype index) const
{
    const QRect r = entryRect(index);
    if (r.isEmpty())
    {
        return;
    }
    const Entry& entry = m_entries.at(index);

    if (entry.isSeparator)
    {
        painter.setPen(QPen(render::blendedOpacity(m_skin.colors.separator, m_skin.opacity), 1));
        if (isHorizontal())
        {
            const qint32 midX = r.left() + r.width() / 2;
            painter.drawLine(midX, kPadding, midX, height() - kPadding);
        }
        else
        {
            const qint32 midY = r.top() + r.height() / 2;
            painter.drawLine(kPadding, midY, width() - kPadding, midY);
        }
        return;
    }

    const bool hovered = (index == m_hoverIndex) && !m_dropActive;

    // 悬停高亮：药丸之间没有面板底，只给整行一层很淡的白色圆角，避免「点了没反馈」
    if (hovered)
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(kHoverFillR, kHoverFillG, kHoverFillB, kHoverFillAlpha));
        painter.drawRoundedRect(r.adjusted(0, 2, 0, -2), kEntryRadius, kEntryRadius);
    }

    // 名称药丸：深色底 + 白字，不跟皮肤走（截图的样式，任何壁纸上都可读）。
    // 位置由 pillRect() 统一算：右边缘与图标保持固定间距，名字长短只向左伸长
    const QRect pill = pillRect(index);
    if (!pill.isEmpty())
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(
            hovered ? QColor(kPillFillHoverR, kPillFillHoverG, kPillFillHoverB, kPillFillAlpha)
                    : QColor(kPillFillR, kPillFillG, kPillFillB, kPillFillAlpha));
        painter.drawRoundedRect(pill, kPillRadius, kPillRadius);

        const QString text =
            fontMetrics().elidedText(entry.name, Qt::ElideRight, kPillMaxTextWidth);
        painter.setPen(QColor(kPillTextR, kPillTextG, kPillTextB, kPillTextAlpha));
        painter.drawText(pill, Qt::AlignCenter, text);
    }

    // 图标贴右边缘（竖排时因此对齐成一列）；已在 loadEntries 预取，无 IO
    if (!entry.icon.isNull())
    {
        const QRect icon = iconRect(index);
        if (!icon.isEmpty())
        {
            entry.icon.paint(&painter, icon, Qt::AlignCenter);
        }
    }
}

void FolderMenu::contextMenuEvent(QContextMenuEvent* event)
{
    // 菜单是独立弹窗：exec() 期间鼠标离开本窗口，先把悬停高亮清掉，避免菜单背后留一行高亮
    m_hoverIndex = -1;
    update();
    // exec() 期间既不自动收起、也不吃外部点击：QMenu 是独立窗口且不在保活区里，
    // 否则 350ms 轮询会在用户点菜单项之前就把本级菜单收掉（连同这个子 QMenu 一起析构）
    setAutoCloseHold(true);
    {
        const std::unique_ptr<QMenu> menu(createContextMenu(event->pos()));
        menu->exec(event->globalPos());
    }
    setAutoCloseHold(false);
    event->accept();
}

void FolderMenu::setAutoCloseHold(bool hold)
{
    if (m_autoCloseHold == hold)
    {
        return;
    }
    m_autoCloseHold = hold;
    if (hold)
    {
        // 暂停期间不累计「在外面待了多久」：恢复后从零开始计时
        m_outsideTracking = false;
        m_autoCloseTimer.stop();
        return;
    }
    m_outsideTracking = false;
    if (isVisible())
    {
        m_autoCloseTimer.start();
    }
}

QMenu* FolderMenu::createContextMenu(const QPoint& localPosition)
{
    const qsizetype index = indexAt(localPosition);
    const bool onRow = index >= 0 && index < m_entries.size();
    const bool onSeparator = onRow && m_entries.at(index).isSeparator;
    const bool onItem = onRow && !onSeparator;

    auto* menu = new QMenu(this);
    // 与 dock 的右键菜单同一套外壳与配色：无边框 + 分层窗口 + 皮肤化样式表
    applyMenuChrome(*menu);
    menu->setStyleSheet(menuStyleSheet(m_skin));
    menu->setMinimumWidth(menuMinimumWidth());
    const qreal dpr = devicePixelRatioF();
    const QColor textColor = menuTextColor(m_skin);

    if (onRow)
    {
        const Entry entry = m_entries.at(index);
        // 分隔线也是子条目：可以上下移、可以删除，只是没有图标设置与打开位置
        if (onItem)
        {
            QAction* editAction = menu->addAction(
                menuIcon(MenuAction::IconSettings, textColor, dpr), tr("图标设置…"));
            connect(editAction, &QAction::triggered, this,
                    [this, entry]()
                    {
                        emit childEditRequested(entry.id);
                    });

            QAction* revealAction = menu->addAction(tr("打开文件位置"));
            // 与 dock 的右键菜单同一判据：只有本地绝对路径才能「定位」，URI 置灰而不是隐藏
            revealAction->setEnabled(core::analyzeLaunchTarget(entry.target).kind ==
                                     core::LaunchTargetKind::LocalPath);
            connect(revealAction, &QAction::triggered, this,
                    [this, entry]()
                    {
                        emit childRevealRequested(entry.id);
                    });

            menu->addSeparator();
        }

        QAction* upAction = menu->addAction(tr("上移"));
        upAction->setEnabled(index > 0);
        connect(upAction, &QAction::triggered, this,
                [this, entry]()
                {
                    emit childMoveRequested(entry.id, -1);
                });

        QAction* downAction = menu->addAction(tr("下移"));
        downAction->setEnabled(index + 1 < m_entries.size());
        connect(downAction, &QAction::triggered, this,
                [this, entry]()
                {
                    emit childMoveRequested(entry.id, 1);
                });

        menu->addSeparator();

        QAction* removeAction =
            menu->addAction(menuIcon(MenuAction::DeleteIcon, textColor, dpr), tr("删除子条目"));
        connect(removeAction, &QAction::triggered, this,
                [this, entry]()
                {
                    emit childRemoveRequested(entry.id);
                });
    }
    else
    {
        // 空白处：唯一有价值的动作是往这个列表里加东西（菜单自己不做增删，写模型在持有者）
        QAction* addAction =
            menu->addAction(menuIcon(MenuAction::AddIcon, textColor, dpr), tr("添加子条目…"));
        connect(addAction, &QAction::triggered, this,
                [this]()
                {
                    emit childAddRequested();
                });
    }
    return menu;
}

void FolderMenu::mousePressEvent(QMouseEvent* event)
{
    Q_UNUSED(event)
}

void FolderMenu::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        const qsizetype i = indexAt(event->position().toPoint());
        if (i >= 0)
        {
            activate(i);
        }
        else
        {
            emit closeRequested();
        }
    }
    QWidget::mouseReleaseEvent(event);
}

void FolderMenu::mouseMoveEvent(QMouseEvent* event)
{
    const qsizetype i = indexAt(event->position().toPoint());
    if (i != m_hoverIndex)
    {
        // 名称常驻在药丸里，不再弹 tooltip
        m_hoverIndex = i;
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void FolderMenu::wheelEvent(QWheelEvent* event)
{
    const qint32 delta =
        event->angleDelta().y() != 0 ? event->angleDelta().y() : event->pixelDelta().y();
    if (delta == 0)
    {
        QWidget::wheelEvent(event);
        return;
    }
    scrollBy(delta > 0 ? -1 : 1);
    event->accept();
}

void FolderMenu::leaveEvent(QEvent* event)
{
    QWidget::leaveEvent(event);
    m_hoverIndex = -1;
    update();
}

void FolderMenu::scrollBy(qint32 delta)
{
    const qsizetype maxFirst = std::max<qsizetype>(0, m_entries.size() - visibleCount());
    if (maxFirst <= 0)
    {
        return;
    }
    const qsizetype next =
        std::clamp<qsizetype>(static_cast<qsizetype>(m_firstVisible) + delta, 0, maxFirst);
    if (next == m_firstVisible)
    {
        return;
    }
    m_firstVisible = next;
    m_hoverIndex = -1;
    doLayout(m_anchorRect, m_anchorEdge);
    update();
}

bool FolderMenu::eventFilter(QObject* watched, QEvent* event)
{
    // 右键菜单弹出 / 模态编辑器打开期间：本过滤器不参与（Esc 归对方的嵌套事件循环，
    // 外部点击也不该把本级菜单收掉）
    if (m_autoCloseHold || QApplication::activeModalWidget() != nullptr)
    {
        return QWidget::eventFilter(watched, event);
    }
    if (event->type() == QEvent::KeyPress)
    {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Escape)
        {
            m_autoCloseTimer.stop();
            emit closeRequested();
            return true;
        }
    }
    if (event->type() == QEvent::MouseButtonPress)
    {
        // 右键菜单（QMenu）弹出期间的点击属于菜单自己的交互：菜单是独立窗口，
        // 点它的条目同样会走到这里，不跳过就会把本级菜单一起关掉
        if (QApplication::activePopupWidget() != nullptr)
        {
            return QWidget::eventFilter(watched, event);
        }
        const auto* me = static_cast<QMouseEvent*>(event);
        const QPoint globalPos = me->globalPosition().toPoint();
        const QRect menuGlobalRect(mapToGlobal(QPoint(0, 0)), size());
        // 只有**左键**点在锚点图标上才是持有者的「开关」语义（再点一次收起）：
        // 右键要照常关掉本级菜单，好让 dock 自己的右键菜单叠上来（否则菜单会绑着
        // 一个可能被删除 / 改动的标题一直留着，放大与自动隐藏也就一直不恢复）
        const bool onAnchor = me->button() == Qt::LeftButton && m_anchorRect.contains(globalPos);
        if (!menuGlobalRect.contains(globalPos) && !onAnchor)
        {
            m_autoCloseTimer.stop();
            emit closeRequested();
        }
    }
    return QWidget::eventFilter(watched, event);
}

void FolderMenu::pollPointer()
{
    if (!isVisible())
    {
        return;
    }
    // 右键菜单弹出中 / 弹出的编辑器是模态窗口时暂停：这两个都是独立窗口，
    // 指针必然不在保活区里；照常轮询会把它在交互途中收掉
    if (m_autoCloseHold || QApplication::activePopupWidget() != nullptr ||
        QApplication::activeModalWidget() != nullptr)
    {
        m_outsideTracking = false;
        return;
    }
    // 拖入文件期间不自动关闭：用户可能正把文件从菜单外拖进来
    if (m_dropActive)
    {
        m_outsideTracking = false;
        return;
    }
    const QPoint global = m_testHasPointer ? m_testPointer : QCursor::pos();
    if (pointerInsideKeepAlive(global))
    {
        m_outsideTracking = false;
        return;
    }
    if (!m_outsideTracking)
    {
        m_outsideTracking = true;
        m_outsideClock.start();
        return;
    }
    if (m_outsideClock.elapsed() >= m_autoCloseDelayMs)
    {
        m_autoCloseTimer.stop();
        emit closeRequested();
    }
}

bool FolderMenu::pointerInsideKeepAlive(const QPoint& globalPosition) const
{
    if (!isVisible())
    {
        return false;
    }
    const QRect menuRect(mapToGlobal(QPoint(0, 0)), size());
    if (menuRect.contains(globalPosition))
    {
        return true;
    }
    // 整个 dock 都算保活区：进入「选择状态」后指针会移到别的 dock 图标上去点它，
    // 若只保活锚点图标，菜单会在指针经过邻居时被 350ms 轮询收掉
    if (m_dockRect.contains(globalPosition))
    {
        return true;
    }
    if (m_anchorRect.isEmpty())
    {
        return false;
    }
    // 复用 dock 的预览保活几何：两个矩形 + 中间通道；光标从菜单移回图标时不会闪断
    return dock::previewKeepAliveZone(m_anchorRect, menuRect).contains(globalPosition);
}

void FolderMenu::activate(qsizetype index)
{
    if (index < 0 || index >= m_entries.size())
    {
        return;
    }

    const Entry& entry = m_entries.at(index);

    // 分隔线：不响应点击
    if (entry.isSeparator)
    {
        return;
    }

    // 启动条目
    if (!entry.target.isEmpty())
    {
        const QFileInfo info(entry.target);
        const QUrl url =
            info.exists() ? QUrl::fromLocalFile(info.absoluteFilePath()) : QUrl(entry.target);
        QDesktopServices::openUrl(url);
    }
    // 激活后关闭菜单：排队发射，避免持有者在事件回调栈内同步 delete 本对象
    QMetaObject::invokeMethod(
        this,
        [this]()
        {
            emit closeRequested();
        },
        Qt::QueuedConnection);
}

}  // namespace my_dock::ui
