/**
 * @file   VideoDecoderSupport.hpp
 * @brief  视频解码的内部常量与 FFmpeg 辅助（打开路径与取帧路径共享）。
 *
 * @details
 * 从 `VideoDecoder.cpp` 的匿名命名空间提升到独立头：`open` 与 `pull` 两个实现文件都需要这些
 * 上限常量与 D3D11 能力判定，留在某个 .cpp 的匿名命名空间里就得各写一份。
 */
#pragma once

#include <QString>
#include <QtGlobal>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/rational.h>
}

namespace my_dock::wallpaper::media::detail
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcVideoDecoder, "mydock.wallpaper.media")

using detail::avErrorString;
using detail::isFrameSizeValid;
using detail::setError;

/// 打开时的探测字节上限：防止恶意文件让 avformat 无限读取。
inline constexpr qint64 kProbeSizeBytes = qint64{8} * 1024 * 1024;

/// 打开时的流分析时长上限（微秒）。
inline constexpr qint64 kAnalyzeDurationUs = 3000000;

/// 封装里允许的最大流数：壁纸视频通常只有一路视频加一路音频。
inline constexpr qint32 kMaxStreams = 32;

/// 取一帧期间最多读取的数据包数：防止只有无关流的文件让 nextFrame 长时间不返回。
inline constexpr qint32 kMaxPacketsPerFrame = 8192;

/// 取一帧期间允许出现的解码错误次数，超过即判定码流损坏。
inline constexpr qint32 kMaxDecodeErrorsPerFrame = 64;

/// 单帧显示时长上限（毫秒）：恶意时间戳不能让播放线程睡死。
inline constexpr qint64 kMaxFrameDurationMs = 1000;

/// 时间戳缺失、无法推导时长时的兜底（约 30 fps）。
inline constexpr qint64 kFallbackFrameDurationMs = 33;

/// 毫秒时间基。
inline constexpr AVRational kMillisecondTimeBase{1, 1000};

/**
 * @brief 判断封装格式是不是静态图片（image2 / *_pipe），它们带「视频流」但不是视频。
 * @param name 解复用器名，可为 nullptr。
 * @return 是静态图片格式返回 true。
 */
inline bool isStillImageFormat(const char* name)
{
    const QByteArray format(name != nullptr ? name : "");
    return format.startsWith("image2") || format.endsWith("_pipe");
}

/**
 * @brief 判断解码器是否支持以设备上下文方式使用 D3D11VA。
 * @param decoder 解码器。
 * @return 支持返回 true。
 */
inline bool supportsD3d11(const AVCodec& decoder)
{
    for (qint32 index = 0;; ++index)
    {
        const AVCodecHWConfig* config = avcodec_get_hw_config(&decoder, index);
        if (config == nullptr)
        {
            return false;
        }
        if (config->device_type == AV_HWDEVICE_TYPE_D3D11VA &&
            (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0)
        {
            return true;
        }
    }
}

/**
 * @brief get_format 回调：优先选 D3D11 硬解像素格式，没有则交给 FFmpeg 默认的软件格式。
 * @param context 解码器上下文。
 * @param formats 解码器给出的候选格式，以 AV_PIX_FMT_NONE 结尾。
 * @return 选定的像素格式。
 * @note 硬解初始化失败时 FFmpeg 会去掉 D3D11 再次回调，于是自动落到软件格式。
 */
AVPixelFormat selectPixelFormat(AVCodecContext* context, const AVPixelFormat* formats)
{
    for (const AVPixelFormat* candidate = formats; *candidate != AV_PIX_FMT_NONE; ++candidate)
    {
        if (*candidate == AV_PIX_FMT_D3D11)
        {
            return *candidate;
        }
    }
    return avcodec_default_get_format(context, formats);
}

/// @brief 把 FFmpeg 的全局日志降到错误级别，进程内只生效一次，避免信息级日志刷屏。
inline void configureFfmpegLogging()
{
    static const bool configured = []
    {
        av_log_set_level(AV_LOG_ERROR);
        return true;
    }();
    Q_UNUSED(configured);
}
}  // namespace
}  // namespace my_dock::wallpaper::media::detail
