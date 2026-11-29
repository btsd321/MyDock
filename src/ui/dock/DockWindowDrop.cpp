/**
 * @file   DockWindowDrop.cpp
 * @brief  外部文件拖入：落点判定、让位动画、插入占位块与 Folder 角标。
 *
 * @details
 * 拖放事件本身由 `ui::UrlDropHandler`（安装在本窗口上的事件过滤器）处理，本文件只接它的
 * 三条信号：
 * - `dragActiveChanged`：切换拖入状态。进入时清掉悬停 / 提示 / 预览、作废上一次落点并抑制
 *   自动隐藏；离开时只收起指示器与为插入位多留的那一格，**保留最后落点**；
 * - `dragMoved`：每次拖动都重算落点 —— 命中 Folder 图标是「加入子项」，其余是「插入新图标」；
 * - `pathsDropped`：松手。**落点以最后一次拖动帧为准**，不再用松手坐标重算（见下面的警告）。
 *
 * 让位动效（参考 Cairo-Dock 的插入指示器）：
 * - 插入模式先给 dock 条多留一格（`m_dropExtraSlots = 1`，只在模式切换时重算一次几何），
 *   在这一格里画虚线半透明占位块；插入点之后的条目沿主轴让开一个格子；
 * - 逐条目的偏移由 `m_dropOffsets` 持有，`advanceDropAnimation()` 按绘制帧率的定时器把它们
 *   指数收敛到目标值（时间常数 45ms ≈ 135ms 到位），`paintEvent` 只读这些预存状态；
 * - 命中 Folder 图标时不展开空槽，只画高亮环与「＋」角标（表示会作为子项加入）。
 *
 * @warning 松手落点**必须**用最后一次 `dragMoved` 记下的 `m_dropInsertIndex` /
 *          `m_dropFolderIndex`，不要在 `pathsDropped` 里按松手坐标重算。原因：
 *          `UrlDropHandler` 会先发 `dragActiveChanged(false)` 再发 `pathsDropped`，那一刻
 *          已经收回了为插入位多留的一格，dock 条会按新宽度重新居中（屏幕放不下时还会被
 *          `DockLayout::centeredBarRect` 夹取），窗口主轴位置与拖动期间可能不同。此时重算
 *          得到的是「收回后几何」下的下标，而用户看到的是「收回前占位块」的位置，落在
 *          边界附近就会差一格。坐标重算只保留给「从未收到 DragMove」（DragEnter 后直接
 *          松手）的兜底路径。
 *
 * @note 拖动期间放大、悬停高亮、名称提示与窗口预览全部让位：它们与让位动画抢同一块区域，
 *       而且松手后光标并不在 dock 上，保留高亮只会误导。
 * @warning `paintEvent` 里不做布局重建、不分配大对象：几何与偏移都在本文件的槽里算好。
 */

#include <QColor>
#include <QCursor>
#include <QList>
#include <QPainter>
#include <QPen>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QToolTip>
#include <QUuid>
#include <QtMath>
#include <algorithm>
#include <utility>

#include "core/DroppedPath.hpp"
#include "core/ItemClassTraits.hpp"
#include "render/Skin.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "ui/dock/DockWindow.hpp"
#include "win/shell/Shortcut.hpp"

namespace my_dock::ui
{
namespace
{
/**
 * @brief 占位虚线框相对图标格子的内缩量（逻辑像素）。
 * @note 内缩让虚线整条落在格子里，不会压到邻居的高亮或运行点。
 */
constexpr qint32 kDropPlaceholderInset = 3;

/**
 * @brief 占位虚线框的最小线宽（逻辑像素）。
 */
constexpr qint32 kDropPlaceholderWidth = 2;

/**
 * @brief 把颜色按「0..1 的进度」整体淡出/淡入。
 * @param color 皮肤里的颜色（已按 opacity 折算）。
 * @param progress 1 表示原样，0 表示完全透明。
 * @return 折算后的颜色；无效色原样返回。
 * @note 与 `render::blendedOpacity` 的区别：那个处理皮肤的透明度档位，这个只处理动画进度。
 */
QColor fadedColor(const QColor& color, qreal progress)
{
    if (!color.isValid())
    {
        return color;
    }
    QColor result = color;
    result.setAlpha(qBound(0, qRound(static_cast<qreal>(color.alpha()) * progress), 255));
    return result;
}

/**
 * @brief 生成新的条目 / 子项标识。
 * @return 8 位无花括号 UUID 片段，与手动添加条目时的口径一致。
 */
QString newItemId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
}

/**
 * @brief 把一组本地路径转换成可加的拖入描述，并按路径键去重。
 * @param paths 待处理的本地路径。
 * @param seen 进 / 出去的重键集合（调用方先填入已存在条目的键）。
 * @return 去重后的描述列表，保持入参顺序。
 */
QList<core::DroppedPath> describeDroppedPaths(const QStringList& paths, QSet<QString>& seen)
{
    QList<core::DroppedPath> dropped;
    dropped.reserve(paths.size());
    for (const QString& path : paths)
    {
        core::DroppedPath described;
        // 解析失败（文件在拖动中被删、快捷方式损坏）只跳过这一条：整批不该因此作废
        if (!win::describeDroppedPath(path, &described))
        {
            qCWarning(lcDock) << "external drop ignored unreadable path:" << path;
            continue;
        }
        const QString key = core::droppedTargetKey(described.target);
        if (key.isEmpty() || seen.contains(key))
        {
            // 同一次拖拽里重复、或该目标已经在 dock / 子列表里：不重复添加
            qCDebug(lcDock) << "external drop skipped duplicate:" << described.displayName;
            continue;
        }
        seen.insert(key);
        dropped.append(described);
    }
    return dropped;
}
}  // namespace

void DockWindow::onExternalDragActiveChanged(bool active)
{
    if (m_externalDragActive == active)
    {
        return;
    }
    m_externalDragActive = active;
    m_visibility.setExternalDragActive(active);

    if (active)
    {
        // 拖入期间 dock 必须留在原位，也不能再弹提示 / 预览 / 放大：它们会和让位动画抢区域
        cancelHide();
        m_tipTimer.stop();
        QToolTip::hideText();
        updateHover(-1);
        m_cursorMain = -1;
        // 放大立即归零：让位平移与放大位移叠加会把邻居推出占位块，
        // 命中也要回到静止矩形（hitIndexAt 在拖入期间走 indexAt）
        m_magnify.snapTo(m_magnify.cursor(), 0.0);
        m_magnify.setAmount(0.0);
        updateMagnifyFrame();
        m_dropIndicatorActive = false;
        m_dropInsertMode = false;
        m_dropInsertIndex = -1;
        m_dropFolderIndex = -1;
        m_dropLaunchpadIndex = -1;
        // 起步时目标偏移全为 0（第一条 dragMoved 进来才决定往哪让）。
        // 偏移值**不清零**：上一次拖拽可能还在收回途中，从这里接着动画才不会跳一下
        if (m_dropOffsets.size() != itemCount())
        {
            m_dropOffsets.resize(itemCount());
        }
        m_dropOffsetTargets.fill(0.0, itemCount());
        m_dropAnimTimer.start();
        update();
        qCDebug(lcDock) << "external drag entered";
        return;
    }

    // 离开或松手：只收指示器与让位目标，**保留最后落点**——紧接着的 pathsDropped 要用它落库。
    // 落点不能按松手坐标重算：此刻几何已回到「没多留一格」的状态，与用户看到的占位块不是
    // 同一基准（屏幕放不下时条还会被夹取），边界附近会差一格
    m_dropIndicatorActive = false;
    refreshDropOffsetTargets();
    // 放大恢复**推迟**到让位偏移收敛、额外槽收回之后（见 advanceDropAnimation()）：
    // 此刻同一图标还会同时叠着 dropShift 与放大 offset，窗口长度也会再跳一次
    m_resumeMagnifyAfterDrop = true;
    // 额外槽**不在这里**收回：偏移还在退回途中，立刻改窗口宽度会把尾部图标裁掉。
    // 等 advanceDropAnimation() 收敛（偏移全 0、占位块淡出）后再 releaseDropSlot()
    m_dropAnimTimer.start();
    update();
    // 光标此时可能正移向文件夹子菜单：菜单开着就不排隐藏（与 leaveEvent 的判定一致）。
    // 用真实光标位置而不是 underMouse()：系统拖放期间它不可靠（Drop 后仍可能为 false）
    if (!cursorOverDock() && m_folderMenu == nullptr)
    {
        scheduleHide();
    }
    qCDebug(lcDock) << "external drag left";
}

void DockWindow::onExternalDragMoved(const QPoint& globalPosition)
{
    if (!m_externalDragActive)
    {
        return;
    }
    // 拖动位置只用来决定落点：换算成窗口局部坐标后与图标矩形比较（不做 IO、不 stat）
    const QPoint local = mapFromGlobal(globalPosition);
    // 启动台图标排在 Folder 之前判定：两者都是「把应用加进别处」的容器落点，
    // 拖到哪个图标上就加到哪个容器里，都不在 dock 里新增图标
    const qsizetype launchpadIndex = launchpadIndexAt(local);
    const qsizetype folderIndex = folderIndexAt(local);
    const qsizetype insertIndex = insertionIndexAt(local);
    if (launchpadIndex >= 0)
    {
        setDropTarget(-1, -1, launchpadIndex);
        return;
    }
    if (folderIndex >= 0)
    {
        setDropTarget(folderIndex, -1);
        return;
    }
    setDropTarget(-1, insertIndex);
}

void DockWindow::onPathsDropped(const QStringList& paths, const QPoint& globalPosition)
{
    // 落点以**最后一次拖动帧**为准：用户看到的就是那个占位块。dragActiveChanged(false)
    // 已经把额外槽收回、条重新居中（屏幕放不下时还会被夹取），此时按松手坐标重算会落在
    // 另一套几何上，边界附近差一格（详见文件头 @warning）
    const bool hasDragTarget =
        m_dropInsertMode || m_dropFolderIndex >= 0 || m_dropLaunchpadIndex >= 0;
    qsizetype folderIndex = -1;
    qsizetype launchpadIndex = -1;
    qsizetype insertIndex = 0;
    if (hasDragTarget)
    {
        folderIndex = m_dropFolderIndex;
        launchpadIndex = m_dropLaunchpadIndex;
        insertIndex = m_dropInsertIndex;
    }
    else
    {
        // 兜底：DragEnter 后直接松手（一个 DragMove 都没收到），只能按松手坐标算一次
        const QPoint local = mapFromGlobal(globalPosition);
        launchpadIndex = launchpadIndexAt(local);
        folderIndex = launchpadIndex >= 0 ? -1 : folderIndexAt(local);
        insertIndex = insertionIndexAt(local);
    }

    resetDropState();

    // 三种落点：加入启动台（dock 图标不动）、作为 Folder 子项、在 dock 里插入新图标
    bool dockItemsChanged = false;
    if (launchpadIndex >= 0)
    {
        // 落位是启动台的**最小空白网格**：用户拖到图标上时不需要关心「插到第几个」
        // （与拖进启动台窗口的插入式落位不同）
        if (!m_launchPad.addFromPathsAtFirstFreeSlot(paths))
        {
            qCInfo(lcDock) << "external drop onto launchpad icon added nothing";
        }
    }
    else if (folderIndex >= 0)
    {
        dockItemsChanged = appendChildrenToFolder(folderIndex, paths);
    }
    else
    {
        dockItemsChanged = insertItemsAt(insertIndex, paths);
    }
    if (!dockItemsChanged)
    {
        // 条目没变（含「只加进了启动台」）：几何也要回到原状（拖入期间可能多留了一格）
        updateScreenGeometry();
        update();
    }
    // 落库后几何已按最终条目数重建、让位偏移与额外槽也已清空：此刻恢复放大最安全
    // （松手时 underMouse() 不可靠在 resumeMagnify() 内部判过，这里只负责放行）
    resumeMagnify();
    // 松手发生在 dock 上，光标此刻就在 dock 里：不能排隐藏（系统拖放期间 underMouse()
    // 不可靠，排了会让 dock 在成功落点后立刻滑走）
    cancelHide();
}

bool DockWindow::appendChildrenToFolder(qsizetype folderIndex, const QStringList& paths)
{
    if (folderIndex < 0 || folderIndex >= itemCount() ||
        m_model.items().at(folderIndex).itemClass != core::ItemClass::Folder)
    {
        return false;
    }

    QList<core::DockItem> items = m_model.items();
    QList<core::DockChildItem>& children = items[folderIndex].children;
    // 已存在的子项也算重复：同一个目标拖两次不该出现两条
    QSet<QString> seen;
    for (const core::DockChildItem& child : std::as_const(children))
    {
        seen.insert(core::droppedTargetKey(child.target));
    }
    const QList<core::DroppedPath> dropped = describeDroppedPaths(paths, seen);
    if (dropped.isEmpty())
    {
        return false;
    }
    for (const core::DroppedPath& described : dropped)
    {
        children.append(core::makeDockChildItemFromDropped(described, newItemId()));
        qCInfo(lcDock) << "external drop added folder child:" << described.displayName << "->"
                       << described.target;
    }

    // 子项不改变 dock 的条数与宽度，仍走统一出口（落盘 + 重绘；图标键不变）
    applyItems(std::move(items), false);
    // 菜单正开着同一个 Folder（按 id 认，下标可能已经变了）：立刻把新子项推回列表
    if (m_folderMenu != nullptr && !m_folderMenuId.isEmpty() &&
        m_model.items().at(folderIndex).id == m_folderMenuId)
    {
        m_folderMenu->refresh(m_model.items().at(folderIndex).children);
    }
    return true;
}

bool DockWindow::insertItemsAt(qsizetype insertIndex, const QStringList& paths)
{
    QList<core::DockItem> items = m_model.items();
    QSet<QString> seen;
    for (const core::DockItem& item : std::as_const(items))
    {
        seen.insert(core::droppedTargetKey(item.target));
    }
    const QList<core::DroppedPath> dropped = describeDroppedPaths(paths, seen);
    if (dropped.isEmpty())
    {
        return false;
    }

    // 多文件一次拖入时保持顺序：插在同一个落点，后面的依次后移一格
    qsizetype index = qBound<qsizetype>(0, insertIndex, items.size());
    for (const core::DroppedPath& described : dropped)
    {
        items.insert(index, core::makeDockItemFromDropped(described, newItemId()));
        ++index;
        qCInfo(lcDock) << "external drop inserted item:" << described.displayName << "->"
                       << described.target;
    }
    applyItems(std::move(items), true);
    return true;
}

void DockWindow::onFolderMenuPathsDropped(const QStringList& paths)
{
    // 按 id 现查目标 Folder：菜单打开期间 dock 顶层条目可能被拖入 / 删除 / 重排，
    // 打开时记住的下标会指错条目（甚至指到另一个 Folder 上）
    const qsizetype folderIndex = itemIndexById(m_folderMenuId);
    if (folderIndex < 0 || m_model.items().at(folderIndex).itemClass != core::ItemClass::Folder)
    {
        // 目标已经不在了（被删除或被改成别的类型）：忽略这次拖入并关掉菜单，
        // 不要退回到「拿旧下标的那个条目」上乱加子项
        qCWarning(lcDock) << "folder menu target is gone, dropping the request";
        closeFolderMenu();
        return;
    }
    // 写模型只在这里发生：FolderMenu 只负责接收拖放并把路径交回来
    appendChildrenToFolder(folderIndex, paths);
}

void DockWindow::closeFolderMenu()
{
    m_folderMenuId.clear();
    if (m_folderMenu == nullptr)
    {
        return;
    }
    m_folderMenu->dismiss();
    // 调用点可能在 FolderMenu 自己的事件回调里（closeRequested / 拖入回调），
    // 同步 delete 会析构调用栈上的发送者，统一 deleteLater
    m_folderMenu->deleteLater();
    m_folderMenu = nullptr;
    if (!cursorOverDock())
    {
        scheduleHide();
    }
}

qsizetype DockWindow::itemIndexById(const QString& id) const
{
    if (id.isEmpty())
    {
        return -1;
    }
    const QList<core::DockItem>& items = m_model.items();
    for (qsizetype index = 0; index < items.size(); ++index)
    {
        if (items.at(index).id == id)
        {
            return index;
        }
    }
    return -1;
}

bool DockWindow::cursorOverDock() const
{
    // 系统拖放期间 underMouse() 不可靠：光标明明压在 dock 上它也可能是 false，
    // 而「能不能松手」正取决于 dock 会不会在这时滑走，所以按屏幕坐标现算
    return rect().contains(mapFromGlobal(QCursor::pos()));
}

qsizetype DockWindow::folderIndexAt(const QPoint& localPosition) const
{
    const qsizetype index = m_layout.indexAt(localPosition, itemCount());
    if (index < 0 || index >= itemCount())
    {
        return -1;
    }
    return m_model.items().at(index).itemClass == core::ItemClass::Folder ? index : -1;
}

qsizetype DockWindow::launchpadIndexAt(const QPoint& localPosition) const
{
    // 命中口径与 folderIndexAt 完全一致，只是认另一类条目：拖到启动台图标上 = 加进启动台
    const qsizetype index = m_layout.indexAt(localPosition, itemCount());
    if (index < 0 || index >= itemCount())
    {
        return -1;
    }
    return m_model.items().at(index).itemClass == core::ItemClass::Launchpad ? index : -1;
}

qsizetype DockWindow::dropBadgeIndex() const
{
    // Folder 与启动台共用「高亮环 + ＋」的容器落点提示。两者互斥（onExternalDragMoved
    // 先判启动台、命中就不再判 Folder），因此取有效的那个即可
    return m_dropFolderIndex >= 0 ? m_dropFolderIndex : m_dropLaunchpadIndex;
}

qsizetype DockWindow::insertionIndexAt(const QPoint& localPosition) const
{
    const qsizetype count = itemCount();
    const qint32 cursor = m_layout.mainAxis(localPosition);
    // 「中心在光标之前」的条目数就是插入下标：0 表示插到最前，count 表示追加到末尾。
    // 用未叠加让位偏移的矩形：让位是观感，命中不能跟着它一起动
    qsizetype index = 0;
    for (qsizetype i = 0; i < count; ++i)
    {
        const QRect rect = m_layout.iconRect(i, count);
        if (rect.isEmpty())
        {
            continue;
        }
        if (m_layout.mainAxis(rect.center()) < cursor)
        {
            ++index;
        }
    }
    return index;
}

qreal DockWindow::dropSlotStride() const
{
    // 「图标 + 间距」就是让位要腾出的那一段；版面还没应用过时退回布局边长与默认间距
    if (!m_layoutMetricsValid)
    {
        return static_cast<qreal>(m_layout.iconSize()) + 12.0;
    }
    return static_cast<qreal>(m_layoutMetrics.iconSize + m_layoutMetrics.spacing);
}

void DockWindow::setDropTarget(qsizetype folderIndex, qsizetype insertIndex,
                               qsizetype launchpadIndex)
{
    // 三个下标互斥：只有「容器落点」（Folder / 启动台）为负时才是插入模式
    const bool insertMode = folderIndex < 0 && launchpadIndex < 0;
    const qsizetype nextInsert = insertMode ? qBound<qsizetype>(0, insertIndex, itemCount()) : -1;
    // -1 是「不是这个容器」的哨兵，**不能**交给 qBound：qBound(0, -1, count-1) 会把它
    // 夹成 0，等于把 index 0 误标成目标。之前 Folder 落点会因此同时带上 launchpad=0，
    // 而 onPathsDropped 先判 launchpad，于是拖到列表菜单的条目被加进了启动台；
    // 反过来拖到启动台时 folder 变成 0，角标画到了左边第一个图标上。
    const auto clampContainerTarget = [this](qsizetype value) -> qsizetype
    {
        if (value < 0 || itemCount() <= 0)
        {
            return -1;
        }
        return std::min(value, itemCount() - 1);
    };
    const qsizetype nextFolder = insertMode ? -1 : clampContainerTarget(folderIndex);
    const qsizetype nextLaunchpad = insertMode ? -1 : clampContainerTarget(launchpadIndex);
    if (m_dropIndicatorActive && m_dropInsertMode == insertMode &&
        m_dropInsertIndex == nextInsert && m_dropFolderIndex == nextFolder &&
        m_dropLaunchpadIndex == nextLaunchpad)
    {
        // 同一个落点每帧都会进来：没有变化就不重算偏移、也不重启动画
        return;
    }
    m_dropInsertMode = insertMode;
    m_dropInsertIndex = nextInsert;
    m_dropFolderIndex = nextFolder;
    m_dropLaunchpadIndex = nextLaunchpad;
    // 指示器（占位块 / 容器角标）与让位动画只看这个标志：收起指示器时保留落点，
    // 松手落库仍用最后拖动帧的 m_dropInsertIndex / m_dropFolderIndex / m_dropLaunchpadIndex
    m_dropIndicatorActive = true;
    if (insertMode)
    {
        // 额外槽只在「本次拖拽第一次需要插入位」时展开；之后在 Folder 与插入位之间
        // 来回扫动只更新偏移，窗口几何不变（否则每扫过一次 Folder 都会重算几何 + 预热）
        reserveDropSlot();
    }
    refreshDropOffsetTargets();
    m_dropAnimTimer.start();
    update();
}

void DockWindow::reserveDropSlot()
{
    if (m_dropExtraSlots > 0)
    {
        return;
    }
    m_dropExtraSlots = 1;
    updateScreenGeometry();
}

void DockWindow::releaseDropSlot()
{
    if (m_dropExtraSlots == 0)
    {
        return;
    }
    m_dropExtraSlots = 0;
    updateScreenGeometry();
}

void DockWindow::refreshDropOffsetTargets()
{
    const qsizetype count = itemCount();
    m_dropOffsetTargets.resize(count);
    if (m_dropOffsets.size() != count)
    {
        m_dropOffsets.resize(count);
    }
    const qreal stride = dropSlotStride();
    for (qsizetype i = 0; i < count; ++i)
    {
        // 插入点及其之后的条目让开一格；Folder 落点、指示器收起后与插入点之前都保持原位
        const bool shift = m_dropIndicatorActive && m_dropInsertMode && m_dropInsertIndex >= 0 &&
                           i >= m_dropInsertIndex;
        m_dropOffsetTargets[i] = shift ? stride : 0.0;
    }
}

void DockWindow::advanceDropAnimation()
{
    // 与帧率无关的指数衰减：按定时器的真实步进收敛（时间常数 45ms，约 135ms 到位）。
    // 这里读 interval() 而不是 1000/fps 的标称值：33/16/11/8ms 才是实际节拍，
    // 用标称值会让 60/120 档的动画比墙钟走得更快
    const qreal frameMs = static_cast<qreal>(m_dropAnimTimer.interval());
    const qreal alpha = 1.0 - qExp(-frameMs / kDropAnimTauMs);
    const qreal openTarget = (m_dropIndicatorActive && m_dropInsertMode) ? 1.0 : 0.0;
    m_dropOpen += (openTarget - m_dropOpen) * alpha;
    if (qAbs(openTarget - m_dropOpen) <= kDropOpenEpsilon)
    {
        m_dropOpen = openTarget;
    }
    bool moving = qAbs(openTarget - m_dropOpen) > kDropOpenEpsilon;

    const qsizetype count = itemCount();
    if (m_dropOffsets.size() != count)
    {
        m_dropOffsets.resize(count);
    }
    for (qsizetype i = 0; i < count; ++i)
    {
        const qreal target = (i < m_dropOffsetTargets.size()) ? m_dropOffsetTargets.at(i) : 0.0;
        qreal& offset = m_dropOffsets[i];
        offset += (target - offset) * alpha;
        if (qAbs(target - offset) <= kDropOffsetEpsilon)
        {
            offset = target;
        }
        else
        {
            moving = true;
        }
    }
    update();
    if (!moving)
    {
        // 收敛就停表：拖拽期间状态不变时也不必每个节拍都重绘一次，
        // 下一次落点变化（setDropTarget）或进出拖拽会重新启动
        m_dropAnimTimer.stop();
        // 指示器已关且偏移全部归零，此刻收回为插入位多留的那一格最安全：
        // 画面里没有任何超出窗口的绘制（提前收会把退回途中的尾部图标裁掉）
        if (!m_dropIndicatorActive)
        {
            releaseDropSlot();
        }
        // 让位偏移与额外槽都收干净了，才把放大交还给悬停状态：
        // 提前恢复会让同一图标同时叠着 dropShift 与放大 offset，窗口长度再跳一次
        if (m_resumeMagnifyAfterDrop)
        {
            m_resumeMagnifyAfterDrop = false;
            resumeMagnify();
        }
    }
}

void DockWindow::resetDropState()
{
    m_externalDragActive = false;
    m_visibility.setExternalDragActive(false);
    m_dropIndicatorActive = false;
    m_dropInsertMode = false;
    m_dropInsertIndex = -1;
    m_dropFolderIndex = -1;
    m_dropLaunchpadIndex = -1;
    m_dropOpen = 0.0;
    m_dropOffsets.clear();
    m_dropOffsetTargets.clear();
    // 额外槽在这里只复位数值：几何由调用方按最终条目数统一重算，避免连算两次
    m_dropExtraSlots = 0;
    m_dropAnimTimer.stop();
    // 落库路径由 onPathsDropped() 在几何重建后自己恢复放大，这里只清待恢复标记
    m_resumeMagnifyAfterDrop = false;
}

void DockWindow::drawDropPlaceholder(QPainter& painter)
{
    if (!m_dropIndicatorActive || !m_dropInsertMode || m_dropInsertIndex < 0 ||
        m_dropOpen <= kDropOpenEpsilon)
    {
        return;
    }
    const qsizetype count = itemCount();
    const qint32 iconSize = m_layout.iconSize();
    // 占位块固定在**未让位**的那一格：邻居让开之后，空出来的正是它
    QRect slot;
    if (m_dropInsertIndex < count)
    {
        slot = m_layout.iconRect(m_dropInsertIndex, count);
    }
    else if (count > 0)
    {
        slot = m_layout.iconRect(count - 1, count);
        const qint32 stride = qRound(dropSlotStride());
        slot.translate(m_layout.orientation() == Qt::Horizontal ? QPoint(stride, 0)
                                                                : QPoint(0, stride));
    }
    else
    {
        // 空 dock：直接摆在条中央，尺寸仍是图标边长
        const QPoint center = rect().center();
        slot = QRect(center.x() - iconSize / 2, center.y() - iconSize / 2, iconSize, iconSize);
    }
    if (slot.isEmpty())
    {
        return;
    }

    const render::SkinSpec& skin = m_skinPainter.skin();
    const QColor penColor =
        fadedColor(render::blendedOpacity(skin.colors.selection, skin.opacity), m_dropOpen);
    const QColor fillColor =
        fadedColor(render::blendedOpacity(skin.colors.hover, skin.opacity), m_dropOpen * 0.6);
    QPen pen(penColor, kDropPlaceholderWidth);
    pen.setStyle(Qt::DashLine);
    pen.setCapStyle(Qt::FlatCap);
    painter.setPen(pen);
    painter.setBrush(fillColor);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.drawRoundedRect(slot.adjusted(kDropPlaceholderInset, kDropPlaceholderInset,
                                          -kDropPlaceholderInset, -kDropPlaceholderInset),
                            skin.metrics.hoverRadius, skin.metrics.hoverRadius);
    painter.setBrush(Qt::NoBrush);
}

void DockWindow::drawDropTargetBadge(QPainter& painter)
{
    // 容器落点（Folder / 启动台）共用同一套高亮环 + 「＋」角标：拖到这里是「加进去」，
    // 不展开空槽，只用高亮与角标表达
    const qsizetype targetIndex = dropBadgeIndex();
    if (!m_dropIndicatorActive || targetIndex < 0 || targetIndex >= itemCount())
    {
        return;
    }
    const qsizetype count = itemCount();
    const QRect iconRect = m_layout.scaledIconRect(targetIndex, count, m_layout.iconSize());
    if (iconRect.isEmpty())
    {
        return;
    }

    const render::SkinSpec& skin = m_skinPainter.skin();
    // 高亮环沿用皮肤悬停高亮的几何（hoverInset / hoverRadius），再套一圈选中色描边：
    // 底边 / 顶边 / 竖直三种停靠下都与其它高亮同形，一眼能认出「松手会加到这个图标里」
    m_skinPainter.paintHover(painter, iconRect);
    const qint32 inset = qMax<qint32>(1, skin.metrics.hoverInset);
    QPen ring(render::blendedOpacity(skin.colors.selection, skin.opacity), 2);
    painter.setPen(ring);
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(iconRect.adjusted(-inset, -inset, inset, inset),
                            skin.metrics.hoverRadius, skin.metrics.hoverRadius);

    // 「＋」角标：右上角小圆 + 两条短线，尺寸随图标边长走（48px 图标约 16px 角标）
    const qint32 badge = qMax<qint32>(12, qRound(static_cast<qreal>(m_layout.iconSize()) * 0.34));
    const QRect badgeRect(iconRect.right() - badge / 2, iconRect.top() - badge / 2, badge, badge);
    painter.setPen(Qt::NoPen);
    painter.setBrush(render::blendedOpacity(skin.colors.selection, skin.opacity));
    painter.drawEllipse(badgeRect);

    QPen plusPen(render::blendedOpacity(skin.colors.text, skin.opacity),
                 qMax<qint32>(1, qRound(static_cast<qreal>(badge) * 0.12)));
    plusPen.setCapStyle(Qt::RoundCap);
    painter.setPen(plusPen);
    const QPoint center = badgeRect.center();
    const qint32 arm = qRound(static_cast<qreal>(badge) * 0.24);
    painter.drawLine(center.x() - arm, center.y(), center.x() + arm, center.y());
    painter.drawLine(center.x(), center.y() - arm, center.x(), center.y() + arm);
    painter.setBrush(Qt::NoBrush);
}
void DockWindow::beginDragShift()
{
    // 只清目标：上一次拖拽或落位的残余偏移交给定时器继续收敛，起拖瞬间不会跳一下
    const qsizetype count = itemCount();
    m_dropOffsetTargets.fill(0.0, count);
    if (m_dropOffsets.size() != count)
    {
        m_dropOffsets.fill(0.0, count);
    }
    m_dropAnimTimer.start();
}

void DockWindow::refreshDragOffsetTargets()
{
    const qsizetype count = itemCount();
    if (m_pressIndex < 0 || m_dragTarget < 0 || count <= 0)
    {
        return;
    }
    m_dropOffsetTargets = m_layout.dragReorderMainOffsets(count, m_pressIndex, m_dragTarget);
    if (m_dropOffsets.size() != count)
    {
        m_dropOffsets.fill(0.0, count);
    }
    m_dropAnimTimer.start();
    update();
}

void DockWindow::commitDragReorder(qsizetype from, qsizetype to)
{
    const qsizetype count = itemCount();
    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
    const qint32 cursorDelta =
        (m_dragCursorMain >= 0) ? m_dragCursorMain - m_layout.mainAxis(m_pressPosition) : 0;

    // 松手前先记住每个条目「此刻画在哪」：被拖条目还叠着光标位移，邻居叠着让位偏移
    QList<qreal> drawn;
    drawn.reserve(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        const QRect rect = m_layout.iconRect(index, count);
        qreal main = horizontal ? rect.x() : rect.y();
        if (index < m_dropOffsets.size())
        {
            main += m_dropOffsets.at(index);
        }
        if (index == from)
        {
            main += cursorDelta;
        }
        drawn.append(main);
    }

    m_dragCommitting = true;
    endPress();
    if (from >= 0 && to >= 0 && from != to && from < count && to < count)
    {
        moveItem(from, to);
    }

    // FLIP：把重排后的版面按「新下标」写回反位移，下一帧从原位置继续，收敛到 0
    m_dropOffsets.fill(0.0, count);
    m_dropOffsetTargets.fill(0.0, count);
    for (qsizetype index = 0; index < count; ++index)
    {
        const qsizetype target = dock::dragMovedIndex(index, from, to);
        if (target < 0 || target >= count)
        {
            continue;
        }
        const QRect rect = m_layout.iconRect(target, count);
        const qreal now = horizontal ? rect.x() : rect.y();
        m_dropOffsets[target] = drawn.at(index) - now;
    }
    m_dragCommitting = false;
    m_resumeMagnifyAfterDrop = true;
    m_dropAnimTimer.start();
    update();
}

void DockWindow::cancelDragShift()
{
    m_dropOffsets.fill(0.0, itemCount());
    m_dropOffsetTargets.fill(0.0, itemCount());
    m_dropAnimTimer.stop();
    update();
}
}  // namespace my_dock::ui
