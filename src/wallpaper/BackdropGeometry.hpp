/**
 * @file   BackdropGeometry.hpp
 * @brief  把视频帧铺满背景窗口时用到的等比缩放与居中裁切计算。
 *
 * @details
 * 背景窗口是固定尺寸的（启动台窗口的物理像素矩形），视频帧的宽高比通常不一样。要铺满且不变形，
 * 只能「等比放大到覆盖整个窗口，再居中裁掉多余部分」（等价于 `KeepAspectRatioByExpanding`
 * 加居中裁切）。
 *
 * 只算「从源帧里取哪一块」：目标矩形永远是整个窗口，源矩形才是裁切后的那一块，
 * 这样 GPU 呈现时可以直接把它作为视频处理器 Blt 的源矩形。
 *
 * @note 只依赖 QtCore；尺寸非法时返回空矩形，调用方按「整帧铺满」处理。
 */
#pragma once

#include <QRectF>
#include <QSizeF>

namespace my_dock::wallpaper
{
/**
 * @brief 计算「铺满目标矩形」时应当从源帧里取的那一块。
 * @param source 源帧尺寸（像素）。
 * @param target 目标矩形尺寸（像素）。
 * @return 源帧里的裁切矩形（保持源帧宽高比的中心区域）；任一尺寸非正时返回空矩形。
 * @note 目标比源更宽时裁掉上下，更高时裁掉左右。
 */
QRectF coverSourceRect(const QSizeF& source, const QSizeF& target);

/**
 * @brief 计算共享纹理环的下一个下标。
 * @param current 当前下标；-1 表示还没写过。
 * @param count 环内纹理数量。
 * @return 下一个下标（0..count-1）；`count <= 0` 时返回 -1。
 */
qint32 nextRingIndex(qint32 current, qint32 count);
}  // namespace my_dock::wallpaper
