/**
 * @file   VideoDecoder.cpp
 * @brief  VideoDecoder 的 FFmpeg 实现：打开与校验、解码状态机、硬解回退与循环。
 *
 * @details
 * 解码按「先排空解码器、再读包喂入」的顺序循环：`avcodec_receive_frame` 返回 EAGAIN 才读下一个包，
 * 文件读完后送入空包冲刷，解码器报 EOF 即一遍播完；循环模式下 seek 回开头并清空解码缓冲。
 * 输入来自创意工坊，视为不可信：只允许本地 file 协议、限制探测量、流数与帧像素数、拒绝非视频流。
 * 裁切与缩放由 FrameScaler 完成。
 *
 * @note
 * - 本文件与 media/ 下的内部头、FrameScaler.cpp 是仅有的包含 libav* 头文件的位置。
 * - 实例不是线程安全的，调用方保证同一时刻只有一个线程使用。
 * - 首次打开时把 FFmpeg 的全局日志级别降到 error，影响整个进程（只在壁纸辅助进程里使用）。
 */
#include <QByteArray>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QThread>
#include <algorithm>

#include "wallpaper/common/media/D3d11FrameScaler.hpp"
#include "wallpaper/common/media/FfmpegHandles.hpp"
#include "wallpaper/common/media/FfmpegUtils.hpp"
#include "wallpaper/common/media/FrameScaler.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"
#include "wallpaper/media/VideoDecoder.hpp"
#include "wallpaper/media/VideoDecoderImpl.hpp"
#include "wallpaper/media/VideoDecoderSupport.hpp"

// D3D11 头必须先在 C++ 链接下引入，FFmpeg 的 C 头再放进 extern "C"：
// hwcontext_d3d11va.h 会包含 d3d11.h，顺序反过来会让 d3d11.h 落进 C 链接里（运算符无法重载）
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

extern "C"
{
#include <libavutil/dict.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/log.h>
#include <libavutil/mathematics.h>
}

namespace my_dock::wallpaper::media
{
using detail::isFrameSizeValid;
using detail::setError;

VideoDecoder::VideoDecoder() : m_impl(std::make_unique<Impl>())
{
}

VideoDecoder::~VideoDecoder() = default;

VideoDecoder::VideoDecoder(VideoDecoder&&) noexcept = default;

VideoDecoder& VideoDecoder::operator=(VideoDecoder&&) noexcept = default;

bool VideoDecoder::open(const QString& path, const Options& options, QString* error)
{
    // 被移动走的实例重新建状态，仍可再次 open
    if (!m_impl)
    {
        m_impl = std::make_unique<Impl>();
    }
    m_impl->release();
    if (!isFrameSizeValid(options.targetSize))
    {
        setError(error, QStringLiteral("输出尺寸无效：%1x%2")
                            .arg(options.targetSize.width())
                            .arg(options.targetSize.height()));
        return false;
    }
    m_impl->options = options;
    return m_impl->openFile(path, options.preferHardware, error);
}

void VideoDecoder::close()
{
    if (m_impl)
    {
        m_impl->release();
    }
}

bool VideoDecoder::isOpen() const
{
    return m_impl && m_impl->format && m_impl->codec;
}

QSize VideoDecoder::sourceSize() const
{
    return m_impl ? m_impl->sourceSize : QSize();
}

bool VideoDecoder::hardwareActive() const
{
    return m_impl && m_impl->hardwareActive;
}

qint32 softwareDecodeThreads(const QSize& sourceSize)
{
    const qint32 cores = qMax<qint32>(1, QThread::idealThreadCount());
    const qint64 pixels = qint64{sourceSize.width()} * qint64{sourceSize.height()};
    if (pixels >= qint64{3840} * 2160)
    {
        return qBound<qint32>(4, cores / 2, 8);
    }
    if (pixels >= qint64{1920} * 1080)
    {
        return qBound<qint32>(2, cores / 4, 4);
    }
    return 2;
}

void VideoDecoder::setTargetSize(const QSize& targetSize)
{
    if (m_impl && isFrameSizeValid(targetSize))
    {
        m_impl->options.targetSize = targetSize;
    }
}

std::optional<DecodedFrame> VideoDecoder::nextFrame(QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("视频未打开"));
        return std::nullopt;
    }
    return m_impl->pull(error);
}

bool VideoDecoder::advance(QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("视频未打开"));
        return false;
    }
    return m_impl->advanceFrame(error);
}

ID3D11Device* VideoDecoder::hardwareDevice() const
{
    // 只从 hwdevice 上下文取：缩放器缓存的那份在解码器重开后可能悬空。
    // 出帧线程每帧都会调到这里，因此不在热路径上打日志
    if (!m_impl || !m_impl->hardwareDevice)
    {
        return nullptr;
    }
    auto* hwDeviceContext = reinterpret_cast<AVHWDeviceContext*>(m_impl->hardwareDevice->data);
    auto* context = hwDeviceContext != nullptr
                        ? reinterpret_cast<AVD3D11VADeviceContext*>(hwDeviceContext->hwctx)
                        : nullptr;
    return context != nullptr ? context->device : nullptr;
}

void VideoDecoder::lockDevice()
{
    if (!m_impl || !m_impl->hardwareDevice)
    {
        return;
    }
    auto* hwDeviceContext = reinterpret_cast<AVHWDeviceContext*>(m_impl->hardwareDevice->data);
    auto* context = hwDeviceContext != nullptr
                        ? reinterpret_cast<AVD3D11VADeviceContext*>(hwDeviceContext->hwctx)
                        : nullptr;
    if (context != nullptr && context->lock != nullptr)
    {
        context->lock(context->lock_ctx);
    }
}

void VideoDecoder::unlockDevice()
{
    if (!m_impl || !m_impl->hardwareDevice)
    {
        return;
    }
    auto* hwDeviceContext = reinterpret_cast<AVHWDeviceContext*>(m_impl->hardwareDevice->data);
    auto* context = hwDeviceContext != nullptr
                        ? reinterpret_cast<AVD3D11VADeviceContext*>(hwDeviceContext->hwctx)
                        : nullptr;
    if (context != nullptr && context->unlock != nullptr)
    {
        context->unlock(context->lock_ctx);
    }
}

std::optional<DecodedFrame> VideoDecoder::takePendingInto(ID3D11Texture2D* presentTarget,
                                                          QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("视频未打开"));
        return std::nullopt;
    }
    if (presentTarget == nullptr)
    {
        return takePending(error);
    }
    if (!m_impl->hardwareActive)
    {
        // 软解帧在系统内存里，写不进共享纹理：让调用方回退像素路径
        setError(error, QStringLiteral("软解路径不能写入共享纹理"));
        return std::nullopt;
    }
    DecodedFrame out;
    const Impl::Take outcome = m_impl->takePendingImage(&out, true, error, presentTarget);
    if (outcome == Impl::Take::Frame)
    {
        return out;
    }
    return std::nullopt;
}

std::optional<DecodedFrame> VideoDecoder::takePending(QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("视频未打开"));
        return std::nullopt;
    }
    DecodedFrame out;
    const Impl::Take outcome = m_impl->takePendingImage(&out, false, error);
    if (outcome == Impl::Take::Frame)
    {
        return out;
    }
    return std::nullopt;
}

qint64 VideoDecoder::pendingDurationMs() const
{
    // 契约：没有待取帧时返回 0，调用方据此判断「本拍没有帧可显示」
    if (m_impl == nullptr || !m_impl->pendingFrame)
    {
        return 0;
    }
    return m_impl->pendingDurationMs;
}

bool VideoDecoder::hasPendingFrame() const
{
    return m_impl != nullptr && m_impl->pendingFrame;
}
}  // namespace my_dock::wallpaper::media
