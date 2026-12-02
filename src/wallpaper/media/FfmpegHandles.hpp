/**
 * @file   FfmpegHandles.hpp
 * @brief  FFmpeg 句柄的 RAII 封装：带自定义删除器的 `std::unique_ptr` 别名。
 *
 * @details
 * 把 AVFormatContext / AVCodecContext / AVFrame / AVPacket / SwsContext / SwrContext /
 * AVBufferRef 的释放函数收进删除器，调用方不再手写 free 配对，任何提前返回路径都不会泄漏。
 *
 * @note
 * - 内部头：只允许被 VideoDecoder.cpp 与同目录实现文件包含，不得出现在对外头文件里，
 *   以免 libav* 头文件泄漏到使用方。
 * - 各删除器对空指针安全，可以直接作为默认构造的成员。
 */
#pragma once

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/buffer.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <memory>

namespace my_dock::wallpaper::media::detail
{
/// @brief AVFormatContext 删除器：按「已打开输入」的方式关闭并释放。
struct FormatContextDeleter
{
    /**
     * @brief 关闭并释放封装上下文。
     * @param context 待释放的上下文，可为空。
     */
    void operator()(AVFormatContext* context) const noexcept
    {
        if (context != nullptr)
        {
            avformat_close_input(&context);
        }
    }
};

/// @brief AVCodecContext 删除器。
struct CodecContextDeleter
{
    /**
     * @brief 释放解码器上下文。
     * @param context 待释放的上下文，可为空。
     */
    void operator()(AVCodecContext* context) const noexcept
    {
        if (context != nullptr)
        {
            avcodec_free_context(&context);
        }
    }
};

/// @brief AVFrame 删除器。
struct FrameDeleter
{
    /**
     * @brief 释放帧及其引用的缓冲。
     * @param frame 待释放的帧，可为空。
     */
    void operator()(AVFrame* frame) const noexcept
    {
        if (frame != nullptr)
        {
            av_frame_free(&frame);
        }
    }
};

/// @brief AVPacket 删除器。
struct PacketDeleter
{
    /**
     * @brief 释放数据包及其引用的缓冲。
     * @param packet 待释放的数据包，可为空。
     */
    void operator()(AVPacket* packet) const noexcept
    {
        if (packet != nullptr)
        {
            av_packet_free(&packet);
        }
    }
};

/// @brief SwsContext 删除器。
struct SwsContextDeleter
{
    /**
     * @brief 释放缩放上下文。
     * @param context 待释放的上下文，可为空。
     */
    void operator()(SwsContext* context) const noexcept
    {
        if (context != nullptr)
        {
            sws_free_context(&context);
        }
    }
};

/// @brief AVBufferRef 删除器（硬件设备上下文等引用计数缓冲）。
struct BufferRefDeleter
{
    /**
     * @brief 释放一次引用。
     * @param buffer 待释放的引用，可为空。
     */
    void operator()(AVBufferRef* buffer) const noexcept
    {
        if (buffer != nullptr)
        {
            av_buffer_unref(&buffer);
        }
    }
};

/// @brief SwrContext 删除器（音频重采样上下文）。
struct SwrContextDeleter
{
    /**
     * @brief 释放重采样上下文。
     * @param context 待释放的上下文，可为空。
     */
    void operator()(SwrContext* context) const noexcept
    {
        if (context != nullptr)
        {
            swr_free(&context);
        }
    }
};

using FormatContextPtr = std::unique_ptr<AVFormatContext, FormatContextDeleter>;  ///< 封装上下文
using CodecContextPtr = std::unique_ptr<AVCodecContext, CodecContextDeleter>;     ///< 解码器上下文
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;                          ///< 帧
using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;                       ///< 数据包
using SwsContextPtr = std::unique_ptr<SwsContext, SwsContextDeleter>;             ///< 缩放上下文
using SwrContextPtr = std::unique_ptr<SwrContext, SwrContextDeleter>;             ///< 重采样上下文
using BufferRefPtr = std::unique_ptr<AVBufferRef, BufferRefDeleter>;              ///< 缓冲引用
}  // namespace my_dock::wallpaper::media::detail
