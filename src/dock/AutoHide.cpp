/**
 * @file   AutoHide.cpp
 * @brief  自动隐藏几何与唤出判定的实现；支持四边停靠。
 *
 * @details
 * 隐藏态把窗口整体移出传入的屏幕边界（一行像素都不留），
 * 唤出判定与显示态无关，只看光标是否进入停靠边 kPeekPx 条带。
 *
 * @note 隐藏目标必须用**物理屏边界**而不是可用区域：可用区域在底部任务栏之上，
 *       而 dock 是置顶窗口，停在那里会被直接画在任务栏上，看起来「只下沉了一点」。
 * @note 这里不做边界裁剪与动画，二者分别由窗口系统与 DockWindow 负责。
 */
#include <algorithm>

#include "dock/AutoHide.hpp"

namespace my_dock::dock
{
AutoHide::Rects AutoHide::computeRects(const QRect& visibleRect, const QRect& screenBounds,
                                       Qt::Edge edge)
{
    Rects rects;
    rects.visible = visibleRect;
    rects.hidden = visibleRect;
    switch (edge)
    {
        case Qt::BottomEdge:
            // 整块移到下边界之外：dock 置顶，留在边界内会被画在任务栏上
            rects.hidden.moveTop(screenBounds.bottom() + 1);
            break;
        case Qt::TopEdge:
            rects.hidden.moveBottom(screenBounds.top() - 1);
            break;
        case Qt::LeftEdge:
            rects.hidden.moveRight(screenBounds.left() - 1);
            break;
        case Qt::RightEdge:
            rects.hidden.moveLeft(screenBounds.right() + 1);
            break;
        default:
            // Qt::Edge 是位标志枚举，非法组合值按底边兜底，与 edgeFromString 一致
            rects.hidden.moveTop(screenBounds.bottom() + 1);
            break;
    }
    return rects;
}

QRect AutoHide::peekHiddenRect(const QRect& visibleRect, const QRect& screenBounds, Qt::Edge edge)
{
    QRect hidden = visibleRect;
    switch (edge)
    {
        case Qt::BottomEdge:
            hidden.moveTop(screenBounds.bottom() - kPeekPx + 1);
            break;
        case Qt::TopEdge:
            hidden.moveBottom(screenBounds.top() + kPeekPx - 1);
            break;
        case Qt::LeftEdge:
            hidden.moveRight(screenBounds.left() + kPeekPx - 1);
            break;
        case Qt::RightEdge:
            hidden.moveLeft(screenBounds.right() - kPeekPx + 1);
            break;
        default:
            hidden.moveTop(screenBounds.bottom() - kPeekPx + 1);
            break;
    }
    return hidden;
}

QRect AutoHide::revealZone(const QRect& screenArea, Qt::Edge edge)
{
    switch (edge)
    {
        case Qt::TopEdge:
            return QRect(screenArea.left(), screenArea.top(), screenArea.width(), kPeekPx);
        case Qt::LeftEdge:
            return QRect(screenArea.left(), screenArea.top(), kPeekPx, screenArea.height());
        case Qt::RightEdge:
            return QRect(screenArea.right() - kPeekPx + 1, screenArea.top(), kPeekPx,
                         screenArea.height());
        case Qt::BottomEdge:
        default:
            // Qt::Edge 是位标志枚举，非法组合值按底边兜底，与 computeRects 一致
            return QRect(screenArea.left(), screenArea.bottom() - kPeekPx + 1, screenArea.width(),
                         kPeekPx);
    }
}

bool AutoHide::shouldReveal(const QPoint& cursor, const QRect& screenArea, Qt::Edge edge,
                            bool fullscreenAppFocused)
{
    // 前台全屏应用聚焦时不自动唤出：dock 置顶，滑出会盖住游戏 / 视频画面
    if (fullscreenAppFocused)
    {
        return false;
    }
    return revealZone(screenArea, edge).contains(cursor);
}

bool AutoHide::isInKeepAliveZone(const QPoint& cursor, const QRect& visibleRect,
                                 const QRect& screenArea, Qt::Edge edge)
{
    // 并集：落在 dock 上（含放大后的矩形）或还贴在唤出条带里，都算「用户还想要它」
    return visibleRect.contains(cursor) || revealZone(screenArea, edge).contains(cursor);
}

QRect AutoHide::reserveTaskbar(const QRect& area, const QRect& screenBounds, Qt::Edge dockEdge,
                               Qt::Edge taskbarEdge, qint32 taskbarThickness)
{
    if (area.isEmpty() || taskbarThickness <= 0 || taskbarEdge != dockEdge)
    {
        return area;
    }

    QRect reserved = area;
    switch (dockEdge)
    {
        case Qt::TopEdge:
        {
            const qint32 inset = std::max(area.top() - screenBounds.top(), taskbarThickness);
            reserved.setTop(screenBounds.top() + inset);
            break;
        }
        case Qt::LeftEdge:
        {
            const qint32 inset = std::max(area.left() - screenBounds.left(), taskbarThickness);
            reserved.setLeft(screenBounds.left() + inset);
            break;
        }
        case Qt::RightEdge:
        {
            const qint32 inset = std::max(screenBounds.right() - area.right(), taskbarThickness);
            reserved.setRight(screenBounds.right() - inset);
            break;
        }
        case Qt::BottomEdge:
        default:
        {
            // Qt::Edge 是位标志枚举，非法组合值按底边兜底，与 computeRects 一致
            const qint32 inset = std::max(screenBounds.bottom() - area.bottom(), taskbarThickness);
            reserved.setBottom(screenBounds.bottom() - inset);
            break;
        }
    }
    // 让位后可能已经不够放窗口：退回原区域，宁可与任务栏重叠也不要变成空矩形
    return reserved.isEmpty() ? area : reserved;
}
}  // namespace my_dock::dock
