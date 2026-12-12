/**
 * @file   DockWindowDrop.cpp
 * @brief  外部文件拖入：落点判定、让位动画与落库。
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
 * - 插入模式先给 dock 条多留一格（控制器持有这个计数，只在模式切换时重算一次几何），
 *   占位块就画在这一格里（绘制见 `DropIndicatorPainter`）；插入点之后的条目沿主轴让开一格；
 * - 逐条目的偏移由 `DockDropAnimation` 持有，它的定时器按绘制帧率步进、把偏移指数收敛到
 *   目标值（时间常数 45ms ≈ 135ms 到位）；窗口的 `advanceDropAnimation()` 只管收敛后的收尾；
 * - 命中 Folder 图标时不展开空槽，落点只记录在容器角标上（表示会作为子项加入）。
 *
 * @warning 松手落点**必须**用最后一次 `dragMoved` 记下的 `m_drop.insertIndex()` /
 *          `m_drop.folderIndex()`，不要在 `pathsDropped` 里按松手坐标重算。原因：
 *          `UrlDropHandler` 会先发 `dragActiveChanged(false)` 再发 `pathsDropped`，那一刻
 *          已经收回了为插入位多留的一格，dock 条会按新宽度重新居中（屏幕放不下时还会被
 *          `DockLayout::centeredBarRect` 夹取），窗口主轴位置与拖动期间可能不同。此时重算
 *          得到的是「收回后几何」下的下标，而用户看到的是「收回前占位块」的位置，落在
 *          边界附近就会差一格。坐标重算只保留给「从未收到 DragMove」（DragEnter 后直接
 *          松手）的兜底路径。
 *
 * @note 拖动期间放大、悬停高亮、名称提示与窗口预览全部让位：它们与让位动画抢同一块区域，
 *       而且松手后光标并不在 dock 上，保留高亮只会误导。
 * @note 落点提示的绘制不在本文件：绘制入口把当前状态装成 `DropIndicatorState` 交给
 *       `DropIndicatorPainter`，本文件只负责算出落点与偏移。
 */

#include <QCursor>
#include <QList>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QToolTip>
#include <QUuid>
#include <algorithm>
#include <utility>

#include "core/DroppedPath.hpp"
#include "core/ItemClassTraits.hpp"
#include "dock/DockLayout.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "ui/dock/DockWindow.hpp"
#include "ui/dock/DockWindow_p.hpp"
#include "win/shell/Shortcut.hpp"

namespace my_dock::ui
{
namespace
{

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
    if (d->m_drop.externalDragActive() == active)
    {
        return;
    }
    // 进入拖拽时把落点与指示器清干净；离开时保留落点供随后的 drop 落库
    d->m_drop.setExternalDragActive(active, active);

    if (active)
    {
        // 拖入期间 dock 必须留在原位，也不能再弹提示 / 预览 / 放大：它们会和让位动画抢区域
        cancelHide();
        d->m_tipTimer.stop();
        QToolTip::hideText();
        updateHover(-1);
        d->m_cursorMain = -1;
        // 放大立即归零：让位平移与放大位移叠加会把邻居推出占位块，
        // 命中也要回到静止矩形（hitIndexAt 在拖入期间走 indexAt）
        d->m_magnify.snapTo(d->m_magnify.cursor(), 0.0);
        d->m_magnify.setAmount(0.0);
        updateMagnifyFrame();

        // 起步时目标偏移全为 0（第一条 dragMoved 进来才决定往哪让）。
        // 偏移值**不清零**：上一次拖拽可能还在收回途中，从这里接着动画才不会跳一下
        d->m_drop.animation().beginShift(itemCount());
        d->m_drop.animation().start();
        update();
        qCDebug(lcDock) << "external drag entered";
        return;
    }

    // 离开或松手：只收指示器与让位目标，**保留最后落点**——紧接着的 pathsDropped 要用它落库。
    // 落点不能按松手坐标重算：此刻几何已回到「没多留一格」的状态，与用户看到的占位块不是
    // 同一基准（屏幕放不下时条还会被夹取），边界附近会差一格
    d->m_drop.clearIndicator();
    d->m_drop.refreshTargets();
    // 放大恢复**推迟**到让位偏移收敛、额外槽收回之后（见 advanceDropAnimation()）：
    // 此刻同一图标还会同时叠着 dropShift 与放大 offset，窗口长度也会再跳一次
    d->m_resumeMagnifyAfterDrop = true;
    // 额外槽**不在这里**收回：偏移还在退回途中，立刻改窗口宽度会把尾部图标裁掉。
    // 等 advanceDropAnimation() 收敛（偏移全 0、占位块淡出）后再 m_drop.releaseExtraSlot()
    d->m_drop.animation().start();
    update();
    // 光标此时可能正移向文件夹子菜单：菜单开着就不排隐藏（与 leaveEvent 的判定一致）。
    // 用真实光标位置而不是 underMouse()：系统拖放期间它不可靠（Drop 后仍可能为 false）
    if (!cursorOverDock() && d->m_folderMenu == nullptr)
    {
        scheduleHide();
    }
    qCDebug(lcDock) << "external drag left";
}

void DockWindow::onExternalDragMoved(const QPoint& globalPosition)
{
    if (!d->m_drop.externalDragActive())
    {
        return;
    }
    // 拖动位置只用来决定落点：换算成窗口局部坐标后与图标矩形比较（不做 IO、不 stat）
    const QPoint local = mapFromGlobal(globalPosition);
    // 启动台图标排在 Folder 之前判定：两者都是「把应用加进别处」的容器落点，
    // 拖到哪个图标上就加到哪个容器里，都不在 dock 里新增图标
    const qsizetype launchpadIndex = indexOfClassAt(local, core::ItemClass::Launchpad);
    const qsizetype folderIndex = indexOfClassAt(local, core::ItemClass::Folder);
    const qsizetype insertIndex = d->m_layout.insertionIndexAt(local, itemCount());
    if (launchpadIndex >= 0)
    {
        d->m_drop.setTarget(-1, -1, launchpadIndex);
        return;
    }
    if (folderIndex >= 0)
    {
        d->m_drop.setTarget(folderIndex, -1);
        return;
    }
    d->m_drop.setTarget(-1, insertIndex);
}

void DockWindow::onPathsDropped(const QStringList& paths, const QPoint& globalPosition)
{
    // 落点以**最后一次拖动帧**为准：用户看到的就是那个占位块。dragActiveChanged(false)
    // 已经把额外槽收回、条重新居中（屏幕放不下时还会被夹取），此时按松手坐标重算会落在
    // 另一套几何上，边界附近差一格（详见文件头 @warning）
    const bool hasDragTarget =
        d->m_drop.insertMode() || d->m_drop.folderIndex() >= 0 || d->m_drop.launchpadIndex() >= 0;
    qsizetype folderIndex = -1;
    qsizetype launchpadIndex = -1;
    qsizetype insertIndex = 0;
    if (hasDragTarget)
    {
        folderIndex = d->m_drop.folderIndex();
        launchpadIndex = d->m_drop.launchpadIndex();
        insertIndex = d->m_drop.insertIndex();
    }
    else
    {
        // 兜底：DragEnter 后直接松手（一个 DragMove 都没收到），只能按松手坐标算一次
        const QPoint local = mapFromGlobal(globalPosition);
        launchpadIndex = indexOfClassAt(local, core::ItemClass::Launchpad);
        folderIndex = launchpadIndex >= 0 ? -1 : indexOfClassAt(local, core::ItemClass::Folder);
        insertIndex = d->m_layout.insertionIndexAt(local, itemCount());
    }

    d->m_drop.reset();
    // reset() 会停掉让位定时器，收敛流程不会再跑：这里必须自己清掉「待恢复放大」标记，
    // 否则 magnifyBlocked() 一直为真，松手之后悬停放大再也不出现
    d->m_resumeMagnifyAfterDrop = false;

    // 三种落点：加入启动台（dock 图标不动）、作为 Folder 子项、在 dock 里插入新图标
    bool dockItemsChanged = false;
    if (launchpadIndex >= 0)
    {
        // 落位是启动台的**最小空白网格**：用户拖到图标上时不需要关心「插到第几个」
        // （与拖进启动台窗口的插入式落位不同）
        if (!d->m_launchPad.addFromPathsAtFirstFreeSlot(paths))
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
        d->m_model.items().at(folderIndex).itemClass != core::ItemClass::Folder)
    {
        return false;
    }

    QList<core::DockItem> items = d->m_model.items();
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
    if (d->m_folderMenu != nullptr && !d->m_folderMenuId.isEmpty() &&
        d->m_model.items().at(folderIndex).id == d->m_folderMenuId)
    {
        d->m_folderMenu->refresh(d->m_model.items().at(folderIndex).children);
    }
    return true;
}

bool DockWindow::insertItemsAt(qsizetype insertIndex, const QStringList& paths)
{
    QList<core::DockItem> items = d->m_model.items();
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
    const qsizetype folderIndex = itemIndexById(d->m_folderMenuId);
    if (folderIndex < 0 || d->m_model.items().at(folderIndex).itemClass != core::ItemClass::Folder)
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
    d->m_folderMenuId.clear();
    if (d->m_folderMenu == nullptr)
    {
        return;
    }
    // 退出「选择状态」（恢复自动隐藏与悬停放大）由 dismiss() 的 stateChanged(false) 在槽里做，
    // 这里只负责收窗口与销毁：两者分开，收起路径再多也不会漏恢复
    d->m_folderMenu->dismiss();
    // 调用点可能在 FolderMenu 自己的事件回调里（closeRequested / 拖入回调），
    // 同步 delete 会析构调用栈上的发送者，统一 deleteLater
    d->m_folderMenu->deleteLater();
    d->m_folderMenu = nullptr;
}

qsizetype DockWindow::itemIndexById(const QString& id) const
{
    if (id.isEmpty())
    {
        return -1;
    }
    const QList<core::DockItem>& items = d->m_model.items();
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

qsizetype DockWindow::indexOfClassAt(const QPoint& localPosition, core::ItemClass itemClass) const
{
    const qsizetype index = d->m_layout.indexAt(localPosition, itemCount());
    if (index < 0 || index >= itemCount())
    {
        return -1;
    }
    return d->m_model.items().at(index).itemClass == itemClass ? index : -1;
}

qreal DockWindow::dropSlotStride() const
{
    // 「图标 + 间距」就是让位要腾出的那一段；版面还没应用过时退回布局边长与默认间距
    if (!d->m_layoutMetricsValid)
    {
        // 版面还没应用过：用布局的默认间距，避免这里和 DockLayout::Metrics 各写一个数
        return static_cast<qreal>(d->m_layout.iconSize()) +
               static_cast<qreal>(dock::DockLayout::Metrics{}.spacing);
    }
    return static_cast<qreal>(d->m_layoutMetrics.iconSize + d->m_layoutMetrics.spacing);
}

void DockWindow::advanceDropAnimation()
{
    // 收敛由 DockDropAnimation 负责；这里只做「收敛之后」的收尾
    const bool moving = d->m_drop.animation().advance(itemCount());
    update();
    if (moving)
    {
        return;
    }
    // 收敛就停表：拖拽期间状态不变时也不必每个节拍都重绘一次，
    // 下一次落点变化（DockDropController::setTarget）或进出拖拽会重新启动
    d->m_drop.animation().stop();
    // 指示器已关且偏移全部归零，此刻收回为插入位多留的那一格最安全：
    // 画面里没有任何超出窗口的绘制（提前收会把退回途中的尾部图标裁掉）
    if (!d->m_drop.indicatorActive())
    {
        d->m_drop.releaseExtraSlot();
    }
    // 让位偏移与额外槽都收干净了，才把放大交还给悬停状态：
    // 提前恢复会让同一图标同时叠着 dropShift 与放大 offset，窗口长度再跳一次
    if (d->m_resumeMagnifyAfterDrop)
    {
        d->m_resumeMagnifyAfterDrop = false;
        resumeMagnify();
    }
}

void DockWindow::beginDragShift()
{
    // 只清目标：上一次拖拽或落位的残余偏移交给定时器继续收敛，起拖瞬间不会跳一下
    d->m_drop.animation().beginShift(itemCount());
    d->m_drop.animation().start();
}

void DockWindow::refreshDragOffsetTargets()
{
    const qsizetype count = itemCount();
    if (d->m_pressIndex < 0 || d->m_dragTarget < 0 || count <= 0)
    {
        return;
    }
    d->m_drop.animation().setTargets(
        d->m_layout.dragReorderMainOffsets(count, d->m_pressIndex, d->m_dragTarget));
    d->m_drop.animation().start();
    update();
}

void DockWindow::commitDragReorder(qsizetype from, qsizetype to)
{
    const qsizetype count = itemCount();
    const bool horizontal = d->m_layout.orientation() == Qt::Horizontal;
    const qint32 cursorDelta = (d->m_dragCursorMain >= 0)
                                   ? d->m_dragCursorMain - d->m_layout.mainAxis(d->m_pressPosition)
                                   : 0;

    // 松手前先记住每个条目「此刻画在哪」：被拖条目还叠着光标位移，邻居叠着让位偏移
    QList<qreal> drawn;
    drawn.reserve(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        const QRect rect = d->m_layout.iconRect(index, count);
        qreal main = horizontal ? rect.x() : rect.y();
        if (index < d->m_drop.animation().offsets().size())
        {
            main += d->m_drop.animation().offsets().at(index);
        }
        if (index == from)
        {
            main += cursorDelta;
        }
        drawn.append(main);
    }

    d->m_dragCommitting = true;
    endPress();
    if (from >= 0 && to >= 0 && from != to && from < count && to < count)
    {
        moveItem(from, to);
    }

    // FLIP：把重排后的版面按「新下标」写回反位移，下一帧从原位置继续，收敛到 0
    d->m_drop.animation().offsets().fill(0.0, count);
    d->m_drop.animation().targets().fill(0.0, count);
    for (qsizetype index = 0; index < count; ++index)
    {
        const qsizetype target = dock::dragMovedIndex(index, from, to);
        if (target < 0 || target >= count)
        {
            continue;
        }
        const QRect rect = d->m_layout.iconRect(target, count);
        const qreal now = horizontal ? rect.x() : rect.y();
        d->m_drop.animation().offsets()[target] = drawn.at(index) - now;
    }
    d->m_dragCommitting = false;
    d->m_resumeMagnifyAfterDrop = true;
    d->m_drop.animation().start();
    update();
}

void DockWindow::cancelDragShift()
{
    d->m_drop.animation().clear();
    update();
}
}  // namespace my_dock::ui
