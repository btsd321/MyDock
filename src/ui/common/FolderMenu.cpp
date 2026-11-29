/**
 * @file   FolderMenu.cpp
 * @brief  FolderMenu 实现：图标式文件夹子菜单、滚动与离开自动关闭。
 *
 * @details
 * 窗口标志与 ThumbnailView 一致：Qt::Tool + Qt::FramelessWindowHint，透明背景，
 * 不出现在任务栏，不抢焦点。图标由 win::IconLoader 提供，与主 dock 共享缓存。
 * 面板背景、边框、悬停与分隔线颜色全部取自 render::SkinSpec 的 panel / text 配色
 * （由 DockWindow 在创建后与换肤时通过 setSkin() 传入），不再有写死常量。
 *
 * 子列表来自 DockItem::children（非磁盘枚举）：
 *   - 条目类型：App / Url / Folder（文件夹快捷方式，点击打开，不递归展开子菜单）/ Separator。
 *   - 子列表不允许嵌套 MENU（MENU 只在主 dock 层存在）。
 *   - 图标在 loadEntries() 阶段通过 IconLoader 预取，drawEntry() 只做绘制。
 *
 * 布局与交互：
 *   - 只显示图标；名称在悬停时用 QToolTip 显示。
 *   - 上下 dock → 竖排图标列；左右 dock → 横排图标行。
 *   - 一次最多显示 maxVisibleItems 个，超出部分滚轮滚动，右侧/底部有滚动条指示。
 *   - 光标离开「菜单 + 锚点图标 + 中间通道」350ms 后自动关闭；拖入文件期间不关闭。
 *
 * 外部点击关闭：
 *   - openAt() 时在 qApp 上安装事件过滤器，拦截菜单外 MouseButtonPress 事件。
 *   - dismiss() 时移除过滤器。
 */
#include <QColor>
#include <QCoreApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QScreen>
#include <QToolTip>
#include <QUrl>
#include <QWheelEvent>
#include <algorithm>

#include "core/DockItem.hpp"
#include "core/DockSettings.hpp"
#include "core/ItemClassTraits.hpp"
#include "dock/DockLayout.hpp"
#include "render/SkinLoader.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "win/shell/IconLoader.hpp"

namespace my_dock::ui
{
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
                    QToolTip::hideText();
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
                        Qt::Edge anchorEdge)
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
    QToolTip::hideText();
    // 记下锚点：追加子项后 refresh() 要按同一锚点重新定位
    m_anchorRect = anchorRect;
    m_anchorEdge = anchorEdge;
    doLayout(anchorRect, anchorEdge);
    QWidget::show();
    QCoreApplication::instance()->installEventFilter(this);
    m_outsideTracking = false;
    m_autoCloseTimer.start();
}

void FolderMenu::dismiss()
{
    m_autoCloseTimer.stop();
    QCoreApplication::instance()->removeEventFilter(this);
    QToolTip::hideText();
    // 锚点跟着一起失效：隐藏后再 refresh() 不能凭空把菜单弹回来
    m_anchorRect = QRect();
    m_dropActive = false;
    m_outsideTracking = false;
    m_hoverIndex = -1;
    QWidget::hide();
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

qint32 FolderMenu::cellExtent(const Entry& entry) const
{
    return entry.isSeparator ? kSeparatorExtent : kCellSize;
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
        std::max<qint32>(kCellSize, (horizontal ? avail.width() : avail.height()) - kPadding * 2);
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
        const qint32 extent = cellExtent(m_entries.at(i));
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

    // 夹取可能改变了起点：按最终起点重算主轴长度
    axis = 0;
    for (qsizetype i = m_firstVisible; i < m_entries.size() && i < m_firstVisible + fit; ++i)
    {
        axis += cellExtent(m_entries.at(i));
    }
    const qint32 cross = kCellSize;
    const qint32 w = horizontal ? axis + kPadding * 2 : cross + kPadding * 2;
    const qint32 h = horizontal ? cross + kPadding * 2 : axis + kPadding * 2;
    resize(w, h);

    // 按弹出方向定位；交叉轴方向与锚点图标居中对齐
    qint32 x = 0;
    qint32 y = 0;
    switch (anchorEdge)
    {
        case Qt::TopEdge:
            // 向下弹出
            x = anchorRect.center().x() - w / 2;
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
            x = anchorRect.center().x() - w / 2;
            y = anchorRect.top() - h - kGap;
            break;
    }

    // 夹紧到屏幕可用区域
    x = qBound(avail.left(), x, std::max(avail.left(), avail.right() - w + 1));
    y = qBound(avail.top(), y, std::max(avail.top(), avail.bottom() - h + 1));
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
        offset += cellExtent(m_entries.at(i));
    }
    const qint32 extent = cellExtent(m_entries.at(index));
    return horizontal ? QRect(offset, kPadding, extent, kCellSize)
                      : QRect(kPadding, offset, kCellSize, extent);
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

    // 整体背景：颜色来自皮肤的面板配色
    p.setPen(QPen(render::blendedOpacity(m_skin.colors.panelBorder, m_skin.opacity), 1));
    p.setBrush(render::blendedOpacity(m_skin.colors.panelBackground, m_skin.opacity));
    p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), kCornerRadius, kCornerRadius);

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
    // 主轴长度并不相等（分隔线 9px、图标 44px）：thumb 与偏移都必须用真实长度算，
    // 否则包含分隔线时会跳，且偏移用「内容总长」会直接把 thumb 画到窗口外
    qint32 totalExtent = 0;
    qint32 leadingExtent = 0;
    qint32 track = 0;
    for (qsizetype i = 0; i < total; ++i)
    {
        const qint32 extent = cellExtent(m_entries.at(i));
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

    // 悬停高亮
    if (index == m_hoverIndex)
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(render::blendedOpacity(m_skin.colors.hover, m_skin.opacity));
        painter.drawRoundedRect(r.adjusted(4, 4, -4, -4), 6, 6);
    }

    // 图标（已在 loadEntries 预取，无 IO）；只显示图标，名称由 tooltip 提供
    if (!entry.icon.isNull())
    {
        const QRect iconRect(r.left() + (r.width() - kIconSize) / 2,
                             r.top() + (r.height() - kIconSize) / 2, kIconSize, kIconSize);
        entry.icon.paint(&painter, iconRect, Qt::AlignCenter);
    }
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
        m_hoverIndex = i;
        if (i >= 0 && !m_entries.at(i).isSeparator && !m_dropActive)
        {
            QToolTip::showText(event->globalPosition().toPoint(), m_entries.at(i).name, this);
        }
        else
        {
            QToolTip::hideText();
        }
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
    QToolTip::hideText();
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
    QToolTip::hideText();
    doLayout(m_anchorRect, m_anchorEdge);
    update();
}

bool FolderMenu::eventFilter(QObject* watched, QEvent* event)
{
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
        const auto* me = static_cast<QMouseEvent*>(event);
        const QPoint globalPos = me->globalPosition().toPoint();
        const QRect menuGlobalRect(mapToGlobal(QPoint(0, 0)), size());
        if (!menuGlobalRect.contains(globalPos))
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
    // 拖入文件期间不自动关闭：用户可能正把文件从菜单外拖进来
    if (m_dropActive)
    {
        m_outsideTracking = false;
        return;
    }
    const QPoint global = m_hasPointerForTesting ? m_pointerForTesting : QCursor::pos();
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

#ifdef MYDOCK_TESTING
void FolderMenu::setPointerForTesting(const QPoint& globalPosition)
{
    m_pointerForTesting = globalPosition;
    m_hasPointerForTesting = true;
    pollPointer();
}

void FolderMenu::setAutoCloseDelayForTesting(qint32 delayMs)
{
    m_autoCloseDelayMs = std::max<qint32>(0, delayMs);
}

qsizetype FolderMenu::firstVisibleForTesting() const
{
    return m_firstVisible;
}

qsizetype FolderMenu::visibleCountForTesting() const
{
    return visibleCount();
}

qint32 FolderMenu::maxVisibleItemsForTesting() const
{
    return m_maxVisibleItems;
}

QRect FolderMenu::entryRectForTesting(qsizetype index) const
{
    return entryRect(index);
}
#endif
}  // namespace my_dock::ui
