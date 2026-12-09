/**
 * @file   FrameScaler.cpp
 * @brief  FrameScaler 实现：cover 裁切区域计算、swscale 上下文缓存与 BGRA 输出。
 *
 * @note QImage 的 ARGB32 在小端机器上按字节是 B G R A，因此 swscale 的目标格式取 BGRA。
 */
#include <algorithm>

#include "wallpaper/common/media/FfmpegUtils.hpp"
#include "wallpaper/common/media/FrameScaler.hpp"

extern "C"
{
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
}

namespace my_dock::wallpaper::media::detail
{
namespace
{
/// 缩放线程数：大分辨率源缩到屏幕尺寸时缩放是主要开销，两线程切片并行。
constexpr qint32 kScalerThreads = 2;

/**
 * @brief 按帧的色彩空间选 swscale 的 YUV→RGB 系数。
 * @param frame 解码帧。
 * @return SWS_CS_* 常量；未标注时按分辨率推断（720 行及以上用 BT.709）。
 */
qint32 scalerColorspace(const AVFrame& frame)
{
    switch (frame.colorspace)
    {
        case AVCOL_SPC_BT709:
            return SWS_CS_ITU709;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
            return SWS_CS_ITU601;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL:
            return SWS_CS_BT2020;
        default:
            return frame.height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601;
    }
}

/**
 * @brief 把数值向下对齐到 2 的幂，结果落在 [min(alignment, limit), limit]。
 * @param value 原值。
 * @param alignment 对齐粒度（2 的幂）。
 * @param limit 上限。
 * @return 对齐后的值。
 */
qint64 alignDown(qint64 value, qint64 alignment, qint64 limit)
{
    const qint64 aligned = value & ~(alignment - 1);
    return std::clamp<qint64>(aligned, std::min(alignment, limit), limit);
}

/// 输出行宽按像素对齐的粒度：swscale 的 SIMD 输出按 8/16 像素成块写，行尾会越过图像宽度。
constexpr qint64 kOutputRowAlignPixels = 32;

/// 输出缓冲末尾多留的行数：最后一行的越界写入落在这里。
constexpr qint64 kOutputTailRows = 1;

/// 32 位像素的字节数。
constexpr qint64 kBytesPerPixel = 4;

/**
 * @brief QImage 外部缓冲的释放回调。
 * @param buffer av_malloc 分配的缓冲。
 */
void freeOutputBuffer(void* buffer)
{
    av_free(buffer);
}

/**
 * @brief 分配带行尾与末行余量的 32 位输出图像，供 swscale 直接写入。
 * @param size 图像尺寸。
 * @param format 32 位像素格式。
 * @return 图像（缓冲由 QImage 在最后一个副本析构时释放）；分配失败返回空图像。
 * @note swscale 的无缩放 YUV→RGB 路径按 SIMD 块写满整块，宽度不是块大小整数倍时会写出行尾，
 *       QImage 默认的紧凑行宽装不下，因此行宽按 kOutputRowAlignPixels 对齐并多留一行。
 *       可见像素全部由 swscale 写入，行尾与末行余量不会被读，所以不预清零：每帧省一次 memset。
 */
QImage allocateOutput(const QSize& size, QImage::Format format)
{
    const qint64 paddedWidth =
        (qint64{size.width()} + kOutputRowAlignPixels - 1) & ~(kOutputRowAlignPixels - 1);
    const qint64 stride = paddedWidth * kBytesPerPixel;
    const qint64 bytes = stride * (qint64{size.height()} + kOutputTailRows);
    auto* buffer = static_cast<uchar*>(av_malloc(static_cast<size_t>(bytes)));
    if (buffer == nullptr)
    {
        return {};
    }
    QImage image(buffer, size.width(), size.height(), static_cast<qsizetype>(stride), format,
                 &freeOutputBuffer, buffer);
    if (image.isNull())
    {
        av_free(buffer);
    }
    return image;
}
}  // namespace

QRect coverCropRect(const QSize& source, const QSize& target, qint32 alignX, qint32 alignY)
{
    const qint64 sw = source.width();
    const qint64 sh = source.height();
    const qint64 tw = target.width();
    const qint64 th = target.height();
    const qint64 ax = std::max<qint64>(1, alignX);
    const qint64 ay = std::max<qint64>(1, alignY);
    qint64 cropW = sw;
    qint64 cropH = sh;
    qint64 x = 0;
    qint64 y = 0;
    if (sw * th > tw * sh)
    {
        // 源更宽：裁掉左右
        cropW = alignDown((sh * tw) / th, ax, sw);
        x = ((sw - cropW) / 2) & ~(ax - 1);
    }
    else if (sw * th < tw * sh)
    {
        // 源更高：裁掉上下
        cropH = alignDown((sw * th) / tw, ay, sh);
        y = ((sh - cropH) / 2) & ~(ay - 1);
    }
    return QRect(static_cast<qint32>(x), static_cast<qint32>(y), static_cast<qint32>(cropW),
                 static_cast<qint32>(cropH));
}

bool FrameScaler::convert(AVFrame* frame, const QSize& target, QImage* image, QString* error)
{
    const QSize frameSize(frame->width, frame->height);
    if (!isFrameSizeValid(frameSize))
    {
        setError(error, QStringLiteral("解码帧尺寸超出允许范围"));
        return false;
    }
    const AVPixFmtDescriptor* descriptor =
        av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format));
    if (descriptor == nullptr)
    {
        setError(error, QStringLiteral("未知的像素格式"));
        return false;
    }
    const QRect crop = coverCropRect(frameSize, target, qint32{1} << descriptor->log2_chroma_w,
                                     qint32{1} << descriptor->log2_chroma_h);
    frame->crop_left = static_cast<size_t>(crop.x());
    frame->crop_top = static_cast<size_t>(crop.y());
    frame->crop_right = static_cast<size_t>(frameSize.width() - crop.x() - crop.width());
    frame->crop_bottom = static_cast<size_t>(frameSize.height() - crop.y() - crop.height());
    qint32 rc = av_frame_apply_cropping(frame, AV_FRAME_CROP_UNALIGNED);
    if (rc < 0)
    {
        setError(error, QStringLiteral("裁切帧失败：%1").arg(avErrorString(rc)));
        return false;
    }
    if (!ensureContext(*frame, target, error))
    {
        return false;
    }
    // 带 alpha 的源由 swscale 输出非预乘 ARGB，转换后再交出；常规视频不透明，直接就是预乘格式
    const bool hasAlpha = (descriptor->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
    QImage output = allocateOutput(
        target, hasAlpha ? QImage::Format_ARGB32 : QImage::Format_ARGB32_Premultiplied);
    if (output.isNull())
    {
        setError(error, QStringLiteral("分配输出图像失败"));
        return false;
    }
    // swscale 的目标平面指针与行跨度数组（打包格式只用第 0 个平面）
    const std::array<quint8*, 4> dstData{output.bits(), nullptr, nullptr, nullptr};
    const std::array<qint32, 4> dstStride{static_cast<qint32>(output.bytesPerLine()), 0, 0, 0};
    rc = sws_scale(m_context.get(), frame->data, frame->linesize, 0, frame->height, dstData.data(),
                   dstStride.data());
    if (rc <= 0)
    {
        setError(error, QStringLiteral("缩放帧失败：%1").arg(avErrorString(rc)));
        return false;
    }
    if (rc != target.height())
    {
        // 输出缓冲不清零：写出的行数不足时末尾会留下未初始化的字节，不能交出
        setError(error,
                 QStringLiteral("缩放帧只写出 %1 行，应为 %2 行").arg(rc).arg(target.height()));
        return false;
    }
    if (hasAlpha)
    {
        // 源带 alpha 时 swscale 给出非预乘 ARGB，转成预乘后再交出（调用方按预乘格式使用）
        output = output.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }
    *image = std::move(output);
    return true;
}

void FrameScaler::reset()
{
    m_context.reset();
    m_key = {};
}

bool FrameScaler::ensureContext(const AVFrame& frame, const QSize& target, QString* error)
{
    const qint32 colorspace = scalerColorspace(frame);
    const qint32 fullRange = frame.color_range == AVCOL_RANGE_JPEG ? 1 : 0;
    const std::array<qint32, 7> key{frame.width,     frame.height, frame.format, target.width(),
                                    target.height(), colorspace,   fullRange};
    if (m_context && key == m_key)
    {
        return true;
    }
    reset();
    m_context.reset(sws_alloc_context());
    if (!m_context)
    {
        setError(error, QStringLiteral("分配缩放上下文失败"));
        return false;
    }
    m_context->src_w = frame.width;
    m_context->src_h = frame.height;
    m_context->src_format = frame.format;
    m_context->dst_w = target.width();
    m_context->dst_h = target.height();
    m_context->dst_format = AV_PIX_FMT_BGRA;
    m_context->flags = SWS_BILINEAR;
    m_context->threads = kScalerThreads;
    const qint32 rc = sws_init_context(m_context.get(), nullptr, nullptr);
    if (rc < 0)
    {
        reset();
        setError(error, QStringLiteral("初始化缩放失败：%1").arg(avErrorString(rc)));
        return false;
    }
    // 只对 YUV 源设置系数与范围；RGB 源 swscale 自行处理
    const AVPixFmtDescriptor* descriptor =
        av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame.format));
    if (descriptor != nullptr && (descriptor->flags & AV_PIX_FMT_FLAG_RGB) == 0)
    {
        qint32* inverseTable = nullptr;
        qint32* table = nullptr;
        qint32 srcRange = 0;
        qint32 dstRange = 0;
        qint32 brightness = 0;
        qint32 contrast = 0;
        qint32 saturation = 0;
        if (sws_getColorspaceDetails(m_context.get(), &inverseTable, &srcRange, &table, &dstRange,
                                     &brightness, &contrast, &saturation) >= 0)
        {
            srcRange = fullRange != 0 ? 1 : srcRange;
            sws_setColorspaceDetails(m_context.get(), sws_getCoefficients(colorspace), srcRange,
                                     table, dstRange, brightness, contrast, saturation);
        }
    }
    m_key = key;
    return true;
}
}  // namespace my_dock::wallpaper::media::detail
