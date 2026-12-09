/**
 * @file   FrameScaler.hpp
 * @brief  解码帧到输出图像的转换：「等比铺满 + 居中裁切」后用 swscale 缩放成 ARGB32 预乘。
 *
 * @details
 * 先在源帧上算出与目标同宽高比的居中区域并用 `av_frame_apply_cropping` 裁掉多余部分，
 * 再把剩余区域缩放到目标尺寸；swscale 上下文按「源尺寸、像素格式、目标尺寸、色彩空间、
 * 色彩范围」缓存，参数不变时复用。
 *
 * @note
 * - 内部头：包含 libav* 头文件，只允许 media/ 下的实现文件包含。
 * - 不是线程安全的，与所属 VideoDecoder 在同一线程使用。
 */
#pragma once

#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <array>

#include "wallpaper/common/media/FfmpegHandles.hpp"

namespace my_dock::wallpaper::media::detail
{
/**
 * @brief 计算「等比铺满 + 居中裁切」时源图上要保留的区域。
 * @param source 源帧尺寸。
 * @param target 输出尺寸。
 * @param alignX 横向对齐粒度（色度横向下采样倍数，2 的幂）。
 * @param alignY 纵向对齐粒度（色度纵向下采样倍数，2 的幂）。
 * @return 源图坐标系下的裁切矩形；与目标同宽高比时是整幅。
 * @note 被裁切方向的偏移与宽高按色度下采样对齐，保证色度平面按整像素裁切、不错位。
 */
QRect coverCropRect(const QSize& source, const QSize& target, qint32 alignX, qint32 alignY);

/**
 * @brief 带缓存的 cover 缩放器。
 */
class FrameScaler final
{
public:
    /**
     * @brief 把一帧按 cover 规则裁切并缩放成输出图像。
     * @param frame 系统内存帧；裁切会改写它的数据指针与尺寸。
     * @param target 输出尺寸，调用方保证已通过尺寸校验。
     * @param image 输出图像，格式为 `QImage::Format_ARGB32_Premultiplied`。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool convert(AVFrame* frame, const QSize& target, QImage* image, QString* error);

    /// @brief 释放缩放上下文，下一帧重新创建。
    void reset();

private:
    /**
     * @brief 按帧参数与输出尺寸准备缩放上下文，参数不变时复用。
     * @param frame 已裁切的系统内存帧。
     * @param target 输出尺寸。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool ensureContext(const AVFrame& frame, const QSize& target, QString* error);

    SwsContextPtr m_context;        ///< 缩放上下文
    std::array<qint32, 7> m_key{};  ///< 当前上下文对应的参数键（全零表示未建）
};
}  // namespace my_dock::wallpaper::media::detail
