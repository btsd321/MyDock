/**
 * @file   BackdropGeometry.hpp
 * @brief  背景帧的纯算术：铺满窗口时的等比缩放裁切，以及共享纹理环的下标轮换。
 *
 * @details
 * 本文件放两组互相独立的纯函数，共同点是**只依赖参数**：不碰设备、不碰状态，因此可以脱离
 * GUI / D3D 直接单测。
 *
 * 一、铺满裁切（几何）。背景窗口是固定尺寸的（启动台窗口的物理像素矩形），视频帧的宽高比
 * 通常不一样。要铺满且不变形，只能「等比放大到覆盖整个窗口，再居中裁掉多余部分」（等价于
 * `KeepAspectRatioByExpanding` 加居中裁切）。这里只算「从源帧里取哪一块」：目标矩形永远是
 * 整个窗口，源矩形才是裁切后的那一块。
 *
 * 二、环下标轮换（不是几何）。共享纹理环按固定顺序轮换写入，`nextRingIndex()` 就是「下一张
 * 是第几张」这条算术；它只被 `BackdropTextureRing` 使用，放在本文件是因为它同样是无状态的
 * 下标换算，和上面的裁切计算一起由单元测试覆盖。
 *
 * @note 只依赖 QtCore；尺寸非法时返回空矩形，调用方按「整帧铺满」处理。
 */
#pragma once

#include <QRectF>
#include <QSizeF>
#include <QtGlobal>

namespace my_dock::wallpaper
{
/**
 * @brief 计算「铺满目标矩形」时应当从源帧里取的那一块。
 * @param source 源帧尺寸（像素）。
 * @param target 目标矩形尺寸（像素）。
 * @return 源帧里的裁切矩形（保持源帧宽高比的中心区域）；任一尺寸非正时返回空矩形。
 * @note 目标比源更宽时裁掉上下，更高时裁掉左右。
 * @note 生产路径用的是整数版 `coverCropRect()`（`media/FrameScaler.hpp`），它还要按色度下采样
 *       对齐裁切边界；本函数是同一套几何的浮点实现，目前只由单元测试使用，用来看住这份换算。
 */
QRectF coverSourceRect(const QSizeF& source, const QSizeF& target);

/**
 * @brief 计算共享纹理环的下一个下标（环形轮换，不是几何计算）。
 * @param current 当前下标；-1 表示还没写过。
 * @param count 环内纹理数量。
 * @return 下一个下标（0..count-1）；`count <= 0` 时返回 -1。
 * @note 越界或负数下标按「从头开始」处理，调用方不必先自行取模。
 */
qint32 nextRingIndex(qint32 current, qint32 count);
}  // namespace my_dock::wallpaper
