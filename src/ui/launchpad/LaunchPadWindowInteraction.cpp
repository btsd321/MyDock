/**
 * @file   LaunchPadWindowInteraction.cpp
 * @brief  启动台窗口的输入、拖放与格子几何：键鼠事件、外部拖入、落格计算与滚动。
 *
 * @details
 * 从 LaunchPadWindow.cpp 拆出：键盘 / 鼠标 / 滚轮事件、外部文件拖入（虚线占位与让位动画）、
 * 格子矩形与落点换算、滚动位置与选择导航的一部分。所有成员都由 LaunchPadWindow 声明，
 * 这里只提供定义。
 */
#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QStyleHints>
#include <QWheelEvent>
#include <QtMath>
#include <utility>

#include "launcher/LaunchPadGrid.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/LaunchPadWindow_p.hpp"

namespace my_dock::ui
{
namespace
{
QRect interpolatedCellRect(const QRect& from, const QRect& to, qreal factor)
{
    if (from.isEmpty())
    {
        return to;
    }
    if (to.isEmpty())
    {
        return from;
    }
    const qreal x = static_cast<qreal>(from.x()) + static_cast<qreal>(to.x() - from.x()) * factor;
    const qreal y = static_cast<qreal>(from.y()) + static_cast<qreal>(to.y() - from.y()) * factor;
    return QRect(qRound(x), qRound(y), from.width(), from.height());
}
}  // namespace

void LaunchPadWindow::keyPressEvent(QKeyEvent* event)
{
    if (slideAnimationBlocksInput())
    {
        event->ignore();
        return;
    }
    switch (event->key())
    {
        case Qt::Key_Escape:
            close();
            return;
        case Qt::Key_PageDown:
            // 单页布局没有"页"：PageDown / PageUp 按一屏滚动
            setScrollOffset(d->m_scrollOffset + qMax<qint32>(1, d->m_gridArea.height()));
            return;
        case Qt::Key_PageUp:
            setScrollOffset(d->m_scrollOffset - qMax<qint32>(1, d->m_gridArea.height()));
            return;
        case Qt::Key_Down:
            moveSelection(1, 0);
            return;
        case Qt::Key_Up:
            moveSelection(-1, 0);
            return;
        case Qt::Key_Right:
            moveSelection(0, 1);
            return;
        case Qt::Key_Left:
            moveSelection(0, -1);
            return;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            // 回车兜底启动第一条（用户可能刚输入完就想直接确认）
            activateSelection(true);
            return;
        case Qt::Key_Space:
            // 空格不兜底：没有选中项就不猜
            activateSelection(false);
            return;
        default:
            break;
    }
    QWidget::keyPressEvent(event);
}

void LaunchPadWindow::mousePressEvent(QMouseEvent* event)
{
    if (slideAnimationBlocksInput())
    {
        event->ignore();
        return;
    }
    if (event->button() == Qt::LeftButton)
    {
        const qsizetype index = indexAt(event->position().toPoint());
        d->m_pressOnBlank = index < 0;
        if (index >= 0)
        {
            d->m_dragFrom = index;
            d->m_dragPressPos = event->position().toPoint();
            d->m_dragActive = false;
            d->m_dragTarget = index;
        }
    }
    QWidget::mousePressEvent(event);
}

void LaunchPadWindow::mouseMoveEvent(QMouseEvent* event)
{
    d->m_cursorPos = event->position().toPoint();
    const qsizetype globalIndex = indexAt(d->m_cursorPos);
    // 单页布局下「页内下标」就是全局下标，命中结果可以直接当悬停下标用
    const qsizetype hovered = globalIndex;

    // 拖动排序：超过系统拖动阈值才算拖动，避免点击时轻微抖动被当成拖动
    if ((event->buttons() & Qt::LeftButton) && d->m_dragFrom >= 0)
    {
        if (!d->m_dragActive &&
            (event->position().toPoint() - d->m_dragPressPos).manhattanLength() >=
                QGuiApplication::styleHints()->startDragDistance())
        {
            d->m_dragActive = true;
            setCursor(Qt::ClosedHandCursor);
            // 进入拖动这一刻虚线网格才出现：必须把整个网格区域重画一次，
            // 之后每帧才只重画脏区（否则虚线只在第一个脏区里出现，看起来像残缺）
            d->m_lastDragDirtyRect = QRect();
            invalidateDragGridCache();
            update(d->m_gridArea);
            repaintDragArea();
        }
        if (d->m_dragActive)
        {
            // 落点按「图标中心」判定（不是光标）：抓边角拖动时两者能差半格，
            // 用光标会出现"图标看着在目标格上、松手却落回原格"
            d->m_dragTarget = dropSlotAt(dragCenter());
            // 只重画被拖图标走过的地方与目标格：整窗重绘壁纸 + 全部图标就是卡顿的来源
            repaintDragArea();
        }
        QWidget::mouseMoveEvent(event);
        return;
    }

    if (hovered != d->m_hoverIndex)
    {
        d->m_hoverIndex = hovered;
        if (hovered >= 0)
        {
            setCursor(Qt::PointingHandCursor);
        }
        else
        {
            unsetCursor();
        }
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void LaunchPadWindow::mouseReleaseEvent(QMouseEvent* event)
{
    if (slideAnimationBlocksInput())
    {
        event->ignore();
        return;
    }
    if (event->button() == Qt::LeftButton)
    {
        const QPoint position = event->position().toPoint();
        const bool wasDragging = d->m_dragActive;
        const qsizetype dragFrom = d->m_dragFrom;

        // 松手坐标才是最终位置：先刷新光标，再按它推导的图标中心判定落点
        // （鼠标事件可能被压缩，最后一次 move 的坐标不一定等于 release 坐标）
        d->m_cursorPos = position;
        // 落点按图标中心算，必须在复位拖动状态之前取
        const QPoint dropCenter = wasDragging ? dragCenter() : QPoint();
        d->m_dragActive = false;
        d->m_dragFrom = -1;
        d->m_dragTarget = -1;
        unsetCursor();
        if (wasDragging)
        {
            // 拖拽结束只提交顺序，不触发启动。
            // 落点必须真的在某个格子内（松手位置命中 indexAt）：拖到放置区域外或格子间隙上
            // 一律取消本次移动，图标回到原位
            const qint32 dropSlot = dropSlotAt(dropCenter.isNull() ? position : dropCenter);

            // 落点与当前槽位相同才算「没变化」；目标槽位已有图标时由数据层互换
            if (dragFrom >= 0 && dropSlot >= 0 && dropSlot != slotOf(dragFrom))
            {
                emit entryMoveRequested(dragFrom, dropSlot);
            }
            update();
            return;
        }
        // 批量编辑态下角标优先命中：点在 ✕ / ✎ 上只发对应信号，绝不启动条目
        if (activateBadgeAt(position))
        {
            return;
        }
        const qsizetype globalIndex = indexAt(position);
        if (globalIndex >= 0)
        {
            activateEntry(globalIndex);
            return;
        }
        // 只有「按下也在空白处」才算点空白：在图标上按下、滑到空白松手不该关窗口；
        // 右键菜单刚收起时的那次点击也不算（否则点菜单项会把启动台连带关掉）
        // 弹出菜单还在（或刚收起）时的那次点击不算点空白：否则点菜单项会把启动台一起关掉
        const bool blankClickGuardActive =
            d->m_blankClickGuard.isValid() &&
            d->m_blankClickGuard.elapsed() < d->m_blankClickSuppressMs;
        if (!d->m_pressOnBlank || QApplication::activePopupWidget() != nullptr ||
            blankClickGuardActive)
        {
            return;
        }
        // 点在空白处：编辑态退出编辑（角标随之消失），普通态直接关闭启动台
        if (d->m_batchEditing)
        {
            setBatchEditing(false);
            return;
        }
        close();
    }
    QWidget::mouseReleaseEvent(event);
}

void LaunchPadWindow::leaveEvent(QEvent* event)
{
    if (d->m_hoverIndex >= 0)
    {
        d->m_hoverIndex = -1;
        unsetCursor();
        update();
    }
    QWidget::leaveEvent(event);
}

void LaunchPadWindow::wheelEvent(QWheelEvent* event)
{
    if (slideAnimationBlocksInput())
    {
        event->ignore();
        return;
    }
    if (d->m_maxScroll <= 0)
    {
        QWidget::wheelEvent(event);
        return;
    }
    // 触控板 / 平滑滚动给的是 pixelDelta，鼠标滚轮给的是 angleDelta：
    // 前者直接按像素滚；后者按 8 单位一档累积，避免 15 / 40 这种小增量被整除成 0
    qint32 deltaPixels = 0;
    const QPoint pixelDelta = event->pixelDelta();
    if (!pixelDelta.isNull())
    {
        deltaPixels = pixelDelta.y();
    }
    else
    {
        d->m_wheelRemainder += event->angleDelta().y();
        const qint32 steps = d->m_wheelRemainder / kWheelStepUnit;
        d->m_wheelRemainder -= steps * kWheelStepUnit;
        deltaPixels = steps * qMax<qint32>(1, d->m_cellSize.height());
    }
    if (deltaPixels == 0)
    {
        // 增量还不足一档：吞掉事件但不滚动，等下一格累加到阈值
        event->accept();
        return;
    }
    setScrollOffset(d->m_scrollOffset - deltaPixels);
    event->accept();
}

QRect LaunchPadWindow::drawnCellRect(qsizetype index) const
{
    // 网格里每个条目固定占自己的槽位；只有被拖动的那个跟着光标走
    QRect cell = flowCellRect(index);
    // 外部拖入的让位：插入位及其之后的条目在「原位 → 下一格」之间按动画进度移动。
    // 逐格平移（而不是按偏移量整体平移）才能在跨行时也保持流式网格的排布
    if (d->m_dropInsertion >= 0 && d->m_dropProgress > 0.0 &&
        index >= static_cast<qsizetype>(d->m_dropInsertion))
    {
        cell = interpolatedCellRect(cell, dropPreviewCellRect(static_cast<qint32>(index) + 1),
                                    launcher::easeOutCubic(d->m_dropProgress));
    }
    if (d->m_dragActive && index == d->m_dragFrom && !cell.isEmpty())
    {
        cell.translate(d->m_cursorPos - d->m_dragPressPos);
    }
    // 入场 / 退场：整格按 dock 边滑入滑出；叠加在让位与拖动之后，三者不会同时出现
    // 拖动 / 外部拖入期间不叠加波浪偏移：两者都从 drawnCellRect 派生，叠在一起会错位
    if (d->m_slidePhase != SlidePhase::Idle && !d->m_dragActive && d->m_dropInsertion < 0 &&
        !cell.isEmpty())
    {
        cell.translate(cellSlideOffset(index));
    }
    return cell;
}

qint32 LaunchPadWindow::slotOf(qsizetype index) const
{
    if (index < 0 || index >= d->m_filtered.size())
    {
        return -1;
    }
    // 数据层给了网格槽位就用它（允许空洞）；没给（例如测试里的假数据源）就按顺序紧排
    const qint32 slot = d->m_filtered.at(index).slot;
    return slot >= 0 ? slot : static_cast<qint32>(index);
}

qint32 LaunchPadWindow::columnOf(qsizetype index, qint32 columns) const
{
    const qint32 slot = slotOf(index);
    if (slot < 0)
    {
        return 0;
    }
    // 列号 = 槽位对行宽取余：槽位可以留空，因此不能用条目下标直接取余
    return slot % qMax<qint32>(1, columns);
}

qint32 LaunchPadWindow::labelExtent() const
{
    // 名称行占高：只在显示名称时占位（图标在「图标区」居中依赖它，两处必须同一口径）
    return settings().showNames ? kLabelGap + fontMetrics().height() : 0;
}

QRect LaunchPadWindow::flowCellRect(qsizetype index) const
{
    if (index < 0 || d->m_flowColumns < 1 || d->m_cellSize.width() <= 0)
    {
        return {};
    }
    // index 是条目下标，格子位置由它的网格槽位决定（槽位可以不连续，中间留空）。
    // 换算本身在 launcher::LaunchPadGrid 里（纯几何，可无 GUI 单测）
    const qint32 slot = slotOf(index);
    if (slot < 0)
    {
        return {};
    }
    const launcher::LaunchPadGrid grid{d->m_cellSize, d->m_gridOrigin,
                                       static_cast<qsizetype>(d->m_flowColumns)};
    return launcher::cellRectForSlot(grid, slot);
}

QPoint LaunchPadWindow::dragCenter() const
{
    if (!d->m_dragActive || d->m_dragFrom < 0)
    {
        return {};
    }
    // 被拖图标画在「原格 + 光标位移」处，它的中心就是判定落点的依据
    const QRect cell = drawnCellRect(d->m_dragFrom);
    return cell.isValid() ? cell.center() : QPoint();
}

qint32 LaunchPadWindow::dropSlotAt(const QPoint& position) const
{
    if (d->m_filtered.isEmpty())
    {
        return -1;
    }
    // 判定规则在 launcher::LaunchPadGrid 里（纯几何，可无 GUI 单测）；
    // 已占槽位用缓存列表，不在每次拖动帧里扫一遍条目
    const launcher::LaunchPadGrid grid{d->m_cellSize, d->m_gridOrigin,
                                       static_cast<qsizetype>(d->m_flowColumns)};
    return launcher::dropSlotFor(grid, d->m_gridArea, position, d->m_occupiedSlots);
}

qint32 LaunchPadWindow::insertionIndexAt(const QPoint& position) const
{
    if (d->m_filtered.isEmpty() || d->m_cellSize.width() <= 0 || d->m_cellSize.height() <= 0 ||
        d->m_flowColumns < 1)
    {
        return 0;
    }
    // 判定规则在 launcher::insertionIndexFor() 里（纯几何，可无 GUI 单测）；
    // 已占槽位用缓存列表，不在每次拖动帧里扫一遍条目
    const launcher::LaunchPadGrid grid{d->m_cellSize, d->m_gridOrigin,
                                       static_cast<qsizetype>(d->m_flowColumns)};
    return launcher::insertionIndexFor(grid, position, d->m_occupiedSlots);
}

QRect LaunchPadWindow::dropPreviewCellRect(qint32 insertion) const
{
    if (d->m_cellSize.width() <= 0 || d->m_cellSize.height() <= 0 || d->m_flowColumns < 1)
    {
        return {};
    }
    if (insertion >= 0 && insertion < static_cast<qint32>(d->m_filtered.size()))
    {
        // 插入位落在某个条目上：占位格就是它的格子，它连同其后的条目整体后移
        return flowCellRect(insertion);
    }
    if (insertion != static_cast<qint32>(d->m_filtered.size()))
    {
        return {};
    }
    // 追加到末尾：占位落在「最后一个条目的下一格」；空列表就是第 0 格
    qint32 slot = 0;
    if (!d->m_filtered.isEmpty())
    {
        const qint32 lastSlot = slotOf(d->m_filtered.size() - 1);
        if (lastSlot < 0)
        {
            return {};
        }
        slot = lastSlot + 1;
    }
    const launcher::LaunchPadGrid grid{d->m_cellSize, d->m_gridOrigin,
                                       static_cast<qsizetype>(d->m_flowColumns)};
    return launcher::cellRectForSlot(grid, slot);
}

void LaunchPadWindow::drawDropPlaceholder(QPainter& painter)
{
    if (d->m_dropInsertion < 0 || d->m_dropProgress <= 0.0)
    {
        return;
    }
    const QRect cell = dropPreviewCellRect(d->m_dropInsertion);
    if (cell.isEmpty())
    {
        return;
    }
    // 占位格按动画进度淡入：一层很淡的 accent 底 + 虚线边框，浅色壁纸上也能看清落点。
    // 只用画笔画刷，不分配位图、不做 IO（paintEvent 每帧都会走到这里）
    const qreal eased = launcher::easeOutCubic(d->m_dropProgress);
    const QColor accent =
        d->m_skin.colors.selection.isValid() ? d->m_skin.colors.selection : QColor(120, 160, 255);
    QColor fill = accent;
    fill.setAlpha(qRound(64.0 * eased));
    fill = render::blendedOpacity(fill, d->m_skin.opacity);
    QColor border = accent;
    border.setAlpha(qRound(210.0 * eased));
    border = render::blendedOpacity(border, d->m_skin.opacity);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(border, 1.0, Qt::DashLine));
    painter.setBrush(fill);
    painter.drawRoundedRect(
        QRectF(cell.adjusted(kDragGridInset, kDragGridInset, -kDragGridInset, -kDragGridInset)),
        kCellRadius, kCellRadius);
    painter.restore();
}

void LaunchPadWindow::onExternalDragMoved(const QPoint& globalPosition)
{
    const qint32 insertion = insertionIndexAt(mapFromGlobal(globalPosition));
    if (insertion == d->m_dropInsertion)
    {
        // 同一格内的移动不必重启动画：否则拖动过程中会一直从 0 重新播放，反而更晃
        return;
    }
    d->m_dropInsertion = insertion;
    d->m_dropExpanding = true;
    // 预览多占一格：内容高度 / 滚动范围要跟着加一行，被让位的末行与末尾占位格才在
    // 可绘制、可滚动范围内（松手 / 拖离时由 resetDropPreview() 恢复）
    updateContentExtent();
    if (d->m_dropProgress <= 0.0)
    {
        // 从「没有占位」进入：让位动画从 0 长到 1
        startDropAnimation();
    }
    // 进度已经到 1 时直接换目标（格子已排开，再播一次只会让条目来回抽动）。
    // 插入位变了会改内容高度与滚动条，这里整窗重绘一次（只在跨格时发生，不是每帧成本）
    update();
}

void LaunchPadWindow::onExternalDragActiveChanged(bool active)
{
    if (active)
    {
        // 拖外部文件时用户只关心落点：悬停高亮、选中高亮与批量编辑角标全部让位
        d->m_hoverIndex = -1;
        d->m_selected = -1;
        if (d->m_batchEditing)
        {
            setBatchEditing(false);
        }
        setCursor(Qt::DragCopyCursor);
        // 上一次拖拽可能还在收回途中：重新拖入时让动画从这个进度继续展开，不闪回 0
        d->m_dropExpanding = true;
        if (d->m_dropInsertion >= 0 && d->m_dropProgress < 1.0)
        {
            startDropAnimation();
        }
        update();
        return;
    }

    unsetCursor();
    d->m_dropExpanding = false;
    if (d->m_dropInsertion < 0)
    {
        // 没有占位可收：确保定时器不再空转
        d->m_dropAnimationTimer.stop();
        d->m_dropProgress = 0.0;
        update();
        return;
    }
    // 拖离 / 松手：让位动画反向收回，占位格随之淡出；到 0 后由 advanceDropAnimation() 清掉下标
    startDropAnimation();
}

void LaunchPadWindow::onExternalPathsDropped(const QStringList& paths, const QPoint& globalPosition)
{
    // 必须用松手坐标重新算一次插入下标：dragActiveChanged(false) 刚被发过，
    // 保存的中间状态可能已经过期（最后一次 DragMove 的坐标不等于松手坐标）
    const qint32 insertion = insertionIndexAt(mapFromGlobal(globalPosition));
    // 落盘由上层负责，窗口先收掉占位与动画：refresh() 会重建列表，留着旧下标只会画错格子
    resetDropPreview();
    update();
    emit entriesDropped(paths, insertion);
}

void LaunchPadWindow::resetDropPreview()
{
    if (d->m_dropInsertion < 0)
    {
        // 没有预览态：只确保定时器不空转（避免 refresh / hide 反复重算内容高度）
        d->m_dropAnimationTimer.stop();
        d->m_dropProgress = 0.0;
        d->m_dropExpanding = false;
        d->m_dropLastTickMs = 0;
        return;
    }
    d->m_dropAnimationTimer.stop();
    d->m_dropInsertion = -1;
    d->m_dropProgress = 0.0;
    d->m_dropExpanding = false;
    d->m_dropLastTickMs = 0;
    // 预览多占的那一格要还回去：内容高度、滚动范围与滚动条都回到真实条目数
    updateContentExtent();
}

void LaunchPadWindow::startDropAnimation()
{
    if (d->m_dropAnimationTimer.isActive())
    {
        // 已经在跑：不重置时钟，否则连续的 start 会把时间基准反复归零、动画几乎不前进
        return;
    }
    d->m_dropAnimationClock.restart();
    d->m_dropLastTickMs = 0;
    d->m_dropAnimationTimer.start();
}

void LaunchPadWindow::advanceDropAnimation()
{
    const qint64 now = d->m_dropAnimationClock.elapsed();
    const qint64 elapsedMs = qMax<qint64>(0, now - d->m_dropLastTickMs);
    d->m_dropLastTickMs = now;
    // 按实际经过时间推进：掉一帧不会让动画走走停停，总时长仍然接近 kDropShiftDurationMs
    const qreal step = static_cast<qreal>(elapsedMs) / static_cast<qreal>(kDropShiftDurationMs);
    const bool expanding = d->m_dropExpanding;
    d->m_dropProgress = qBound<qreal>(0.0, d->m_dropProgress + (expanding ? step : -step), 1.0);

    if ((expanding && d->m_dropProgress >= 1.0) || (!expanding && d->m_dropProgress <= 0.0))
    {
        d->m_dropAnimationTimer.stop();
        if (!expanding)
        {
            // 收回完成：占位下标真正清空，内容高度回到真实条目数；滚动条可能随之消失，
            // 动画已经结束，这里整窗重绘一次不算每帧成本
            d->m_dropInsertion = -1;
            updateContentExtent();
            update();
            return;
        }
    }
    // 动画只用重画网格区域（含预览多出来的一格），不整窗重绘壁纸与空态
    update(paintClipRect());
}

void LaunchPadWindow::setScrollOffset(qint32 offset)
{
    const qint32 clamped = qBound<qint32>(0, offset, d->m_maxScroll);
    if (clamped == d->m_scrollOffset)
    {
        return;
    }
    d->m_scrollOffset = clamped;
    // 排版原点随滚动量整体上移，命中测试与绘制都从它派生，因此只改这一个值
    d->m_gridOrigin.setY(d->m_gridArea.top() - d->m_scrollOffset);
    invalidateDragGridCache();
    update();
}

qsizetype LaunchPadWindow::indexAt(const QPoint& position) const
{
    const qint32 slot = slotAtPosition(position);
    if (slot < 0)
    {
        return -1;
    }
    // 槽位可以不连续：按「槽位 → 下标」缓存查表，命中不再扫全表
    const auto found = d->m_slotToIndex.constFind(slot);
    return found == d->m_slotToIndex.constEnd() ? -1 : found.value();
}

qint32 LaunchPadWindow::slotAtPosition(const QPoint& position) const
{
    if (d->m_cellSize.width() <= 0 || d->m_cellSize.height() <= 0 || d->m_flowColumns < 1)
    {
        return -1;
    }
    if (!d->m_gridArea.contains(position))
    {
        return -1;
    }
    const qint32 relativeX = position.x() - d->m_gridOrigin.x();
    const qint32 relativeY = position.y() - d->m_gridOrigin.y();
    if (relativeX < 0 || relativeY < 0)
    {
        return -1;
    }
    const qsizetype column = relativeX / d->m_cellSize.width();
    const qsizetype row = relativeY / d->m_cellSize.height();
    if (column >= d->m_flowColumns)
    {
        return -1;
    }
    return static_cast<qint32>(row * d->m_flowColumns + column);
}

}  // namespace my_dock::ui
