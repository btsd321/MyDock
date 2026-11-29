/**
 * @file   MagnifyFrame.cpp
 * @brief  放大帧的矩形与命中映射实现（判据见头文件）。
 */
#include "dock/MagnifyFrame.hpp"

namespace my_dock::dock
{
QRect frameItemRect(const DockLayout& layout, const MagnifyLayout& frame, qint32 leadingShift,
                    qsizetype index, qsizetype count)
{
    QRect rest = layout.iconRect(index, count);
    if (rest.isEmpty())
    {
        return {};
    }
    const bool horizontal = layout.orientation() == Qt::Horizontal;
    if (leadingShift != 0)
    {
        rest.translate(horizontal ? QPoint(leadingShift, 0) : QPoint(0, leadingShift));
    }
    const qreal scale = frame.scales.value(index, 1.0);
    const qreal offset = frame.offsets.value(index, 0.0);
    return magnifiedItemRect(rest, scale, offset, layout.orientation());
}

qsizetype hitIndexAt(const DockLayout& layout, const MagnifyLayout& frame, qint32 leadingShift,
                     const QPoint& position, qsizetype count, bool dragGeometry)
{
    if (count <= 0)
    {
        return -1;
    }
    if (dragGeometry)
    {
        // 拖拽期间放大强度为 0：命中必须回到静止布局，与让位 / 插入位的几何同源
        return layout.indexAt(position, count);
    }
    return layout.indexAtMagnified(position, count, frame.scales, frame.offsets, leadingShift);
}
}  // namespace my_dock::dock
