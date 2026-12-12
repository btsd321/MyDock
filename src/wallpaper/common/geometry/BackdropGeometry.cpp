/**
 * @file   BackdropGeometry.cpp
 * @brief  BackdropGeometry 的实现：等比覆盖 + 居中裁切的源矩形计算，以及环下标轮换。
 */
#include <QtGlobal>

#include "wallpaper/common/geometry/BackdropGeometry.hpp"

namespace my_dock::wallpaper
{
qint32 nextRingIndex(qint32 current, qint32 count)
{
    if (count <= 0)
    {
        return -1;
    }
    if (current < 0 || current >= count)
    {
        return 0;
    }
    return (current + 1) % count;
}

QRectF coverSourceRect(const QSizeF& source, const QSizeF& target)
{
    if (!(source.width() > 0.0) || !(source.height() > 0.0) || !(target.width() > 0.0) ||
        !(target.height() > 0.0))
    {
        return {};
    }
    const qreal sourceAspect = source.width() / source.height();
    const qreal targetAspect = target.width() / target.height();
    if (qFuzzyCompare(sourceAspect, targetAspect))
    {
        return QRectF(QPointF(0.0, 0.0), source);
    }
    if (sourceAspect > targetAspect)
    {
        // 源更宽：以高度为准，左右各裁掉一部分
        const qreal width = source.height() * targetAspect;
        return QRectF((source.width() - width) / 2.0, 0.0, width, source.height());
    }
    // 源更高：以宽度为准，上下各裁掉一部分
    const qreal height = source.width() / targetAspect;
    return QRectF(0.0, (source.height() - height) / 2.0, source.width(), height);
}
}  // namespace my_dock::wallpaper
