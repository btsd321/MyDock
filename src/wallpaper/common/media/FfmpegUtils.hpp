/**
 * @file   FfmpegUtils.hpp
 * @brief  视频解码实现共用的小工具：错误输出、FFmpeg 错误码文本与帧尺寸上限校验。
 *
 * @note
 * 内部头：包含 libav* 头文件，只允许 media/ 下的实现文件包含，不得出现在对外头文件里。
 */
#pragma once

#include <QSize>
#include <QString>
#include <QtGlobal>
#include <array>

#include "wallpaper/common/types/WallpaperTypes.hpp"

extern "C"
{
#include <libavutil/error.h>
}

namespace my_dock::wallpaper::media::detail
{
/// 源帧与输出帧的单边像素上限，与 rhi 的 kMaxTextureEdge 一致。
inline constexpr qint32 kMaxFrameEdge = 16384;

/**
 * @brief 写入错误信息。
 * @param error 输出位置，可为 nullptr。
 * @param message 错误描述。
 */
inline void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 把 FFmpeg 错误码转成可读文本。
 * @param code FFmpeg 返回的负错误码。
 * @return 错误描述。
 */
inline QString avErrorString(qint32 code)
{
    std::array<char, AV_ERROR_MAX_STRING_SIZE> buffer{};
    av_strerror(code, buffer.data(), buffer.size());
    return QString::fromUtf8(buffer.data());
}

/**
 * @brief 判断帧尺寸是否在允许范围内（源帧与输出帧共用同一上限）。
 * @param size 待检查尺寸。
 * @return 非空、单边不超过 kMaxFrameEdge、总像素不超过 kMaxBackdropFramePixels 时为 true。
 */
inline bool isFrameSizeValid(const QSize& size)
{
    return !size.isEmpty() && size.width() <= kMaxFrameEdge && size.height() <= kMaxFrameEdge &&
           qint64{size.width()} * qint64{size.height()} <= kMaxBackdropFramePixels;
}
}  // namespace my_dock::wallpaper::media::detail
