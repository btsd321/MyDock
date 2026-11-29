/**
 * @file   MagnifyCursor.cpp
 * @brief  放大光标换算实现（判据见头文件）。
 */
#include <algorithm>

#include "dock/MagnifyCursor.hpp"

namespace my_dock::dock
{
qreal magnifyCursorSpan(const DockLayout& layout, qsizetype count)
{
    if (count <= 0)
    {
        return 0.0;
    }
    const bool horizontal = layout.orientation() == Qt::Horizontal;
    const QRect first = layout.iconRect(0, count);
    const QRect last = layout.iconRect(count - 1, count);
    const qreal start = horizontal ? static_cast<qreal>(first.x()) : static_cast<qreal>(first.y());
    const qreal end = horizontal ? static_cast<qreal>(last.x() + last.width())
                                 : static_cast<qreal>(last.y() + last.height());
    return std::max<qreal>(0.0, end - start);
}

qreal magnifyCursorValue(const DockLayout& layout, qsizetype count, const QRect& restRect,
                         const QPoint& pointerGlobal)
{
    if (count <= 0 || restRect.isEmpty())
    {
        return -1.0;
    }
    const bool horizontal = layout.orientation() == Qt::Horizontal;
    const QRect first = layout.iconRect(0, count);
    const qreal firstStart =
        horizontal ? static_cast<qreal>(first.x()) : static_cast<qreal>(first.y());
    // 指针与静止矩形都按屏幕坐标算：窗口变长后局部坐标会整体漂移，反推会偏一个 leading
    const qreal pointerMain = static_cast<qreal>(layout.mainAxis(pointerGlobal));
    const qreal restMain = static_cast<qreal>(layout.mainAxis(restRect.topLeft()));
    const qreal span = magnifyCursorSpan(layout, count);
    return std::clamp(pointerMain - restMain - firstStart, 0.0, span);
}
}  // namespace my_dock::dock
