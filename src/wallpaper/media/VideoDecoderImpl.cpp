/**
 * @file   VideoDecoderImpl.cpp
 * @brief  VideoDecoder 的打开路径：探测输入、选流、建设备/解码器与硬解回退。
 *
 * @note 本文件按职责承载 `VideoDecoder::Impl` 的一部分方法（打开路径 /
 * 取帧路径），而不是独立协作类： `Impl`
 * 的状态（解码器、格式上下文、缩放器）被两条路径共享，抽成两个类会把同一份状态
 *       复制两份。文件头因此说明这份拆分是按职责分文件而非按 TU 切类，后续若要再降行数，
 *       应优先把「硬解建链」抽成独立协作类。
 */
#include "wallpaper/media/VideoDecoderImpl.hpp"
#include "wallpaper/media/VideoDecoderSupport.hpp"

namespace my_dock::wallpaper::media
{
Q_LOGGING_CATEGORY(lcVideoDecoder, "mydock.wallpaper.media")

using namespace detail;

bool VideoDecoder::Impl::openFile(const QString& filePath, bool useHardware, QString* error)
{
    release();
    configureFfmpegLogging();
    const QFileInfo info(filePath);
    if (!info.isFile())
    {
        setError(error, QStringLiteral("视频文件不存在：%1").arg(info.fileName()));
        return false;
    }
    if (info.size() <= 0)
    {
        setError(error, QStringLiteral("视频文件为空：%1").arg(info.fileName()));
        return false;
    }
    if (!openInput(info.absoluteFilePath(), error) || !selectStream(error))
    {
        release();
        return false;
    }
    const AVStream& stream = *format->streams[streamIndex];
    if (!openCodec(stream, useHardware, error))
    {
        release();
        return false;
    }
    packet.reset(av_packet_alloc());
    decoded.reset(av_frame_alloc());
    if (!packet || !decoded)
    {
        setError(error, QStringLiteral("分配解码缓冲失败"));
        release();
        return false;
    }
    path = filePath;
    qCInfo(lcVideoDecoder) << "opened" << info.fileName() << sourceSize
                           << (hardwareActive ? "d3d11va" : "software");
    return true;
}

/**
 * @brief 打开封装：只允许本地 file 协议，并限制探测量与流数。
 * @param filePath 绝对路径。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool VideoDecoder::Impl::openInput(const QString& filePath, QString* error)
{
    AVFormatContext* raw = avformat_alloc_context();
    if (raw == nullptr)
    {
        setError(error, QStringLiteral("分配封装上下文失败"));
        return false;
    }
    raw->probesize = kProbeSizeBytes;
    raw->max_analyze_duration = kAnalyzeDurationUs;
    raw->max_streams = kMaxStreams;
    // 显式 file: 前缀 + 协议白名单：路径不会被当成 URL，嵌套打开（如 concat）也只能读本地文件；
    // Windows 上 FFmpeg 的文件路径按 UTF-8 解释，中文路径用 toUtf8
    const QByteArray url = QByteArrayLiteral("file:") + filePath.toUtf8();
    AVDictionary* openOptions = nullptr;
    av_dict_set(&openOptions, "protocol_whitelist", "file", 0);
    // 失败时 avformat_open_input 会释放 raw 并置空
    const qint32 rc = avformat_open_input(&raw, url.constData(), nullptr, &openOptions);
    av_dict_free(&openOptions);
    if (rc < 0)
    {
        setError(error, QStringLiteral("无法打开视频：%1").arg(avErrorString(rc)));
        return false;
    }
    format.reset(raw);
    if (isStillImageFormat(format->iformat != nullptr ? format->iformat->name : nullptr))
    {
        setError(error, QStringLiteral("文件是静态图片，不是视频"));
        return false;
    }
    const qint32 infoRc = avformat_find_stream_info(format.get(), nullptr);
    if (infoRc < 0)
    {
        setError(error, QStringLiteral("无法读取流信息：%1").arg(avErrorString(infoRc)));
        return false;
    }
    return true;
}

/**
 * @brief 选最佳视频流并校验源尺寸，其余流全部丢弃不读。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool VideoDecoder::Impl::selectStream(QString* error)
{
    const qint32 index = av_find_best_stream(format.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (index < 0)
    {
        setError(error, QStringLiteral("文件里没有视频流"));
        return false;
    }
    const AVStream& stream = *format->streams[index];
    if ((stream.disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
    {
        setError(error, QStringLiteral("文件里只有封面图，没有视频流"));
        return false;
    }
    const QSize size(stream.codecpar->width, stream.codecpar->height);
    if (!isFrameSizeValid(size))
    {
        setError(
            error,
            QStringLiteral("视频尺寸超出允许范围：%1x%2").arg(size.width()).arg(size.height()));
        return false;
    }
    for (quint32 i = 0; i < format->nb_streams; ++i)
    {
        format->streams[i]->discard =
            static_cast<qint32>(i) == index ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
    streamIndex = index;
    sourceSize = size;
    timeBase = stream.time_base;
    startTimestamp = stream.start_time != AV_NOPTS_VALUE ? stream.start_time : 0;
    const AVRational rate =
        stream.avg_frame_rate.num > 0 ? stream.avg_frame_rate : stream.r_frame_rate;
    if (rate.num > 0 && rate.den > 0)
    {
        averageFrameMs =
            std::clamp<qint64>(av_rescale(1000, rate.den, rate.num), 1, kMaxFrameDurationMs);
    }
    return true;
}

/**
 * @brief 打开解码器：可用时先试 D3D11VA，失败静默回退软解。
 * @param stream 视频流。
 * @param useHardware 是否尝试硬解。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool VideoDecoder::Impl::openCodec(const AVStream& stream, bool useHardware, QString* error)
{
    const AVCodec* decoder = avcodec_find_decoder(stream.codecpar->codec_id);
    if (decoder == nullptr)
    {
        setError(error, QStringLiteral("没有可用的视频解码器"));
        return false;
    }
    if (useHardware && supportsD3d11(*decoder))
    {
        QString hardwareError;
        if (createCodec(stream, *decoder, true, &hardwareError))
        {
            return true;
        }
        qCInfo(lcVideoDecoder) << "d3d11va unavailable, using software:" << hardwareError;
    }
    return createCodec(stream, *decoder, false, error);
}

/**
 * @brief 建并打开一个解码器上下文。
 * @param stream 视频流。
 * @param decoder 解码器。
 * @param hardware 是否挂 D3D11VA 设备。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true，结果存进 codec / hardwareDevice。
 */
bool VideoDecoder::Impl::createCodec(const AVStream& stream, const AVCodec& decoder, bool hardware,
                                     QString* error)
{
    codec.reset();
    hardwareDevice.reset();
    hardwareActive = false;
    detail::CodecContextPtr context(avcodec_alloc_context3(&decoder));
    if (!context)
    {
        setError(error, QStringLiteral("分配解码器上下文失败"));
        return false;
    }
    qint32 rc = avcodec_parameters_to_context(context.get(), stream.codecpar);
    if (rc < 0)
    {
        setError(error, QStringLiteral("解码参数无效：%1").arg(avErrorString(rc)));
        return false;
    }
    context->pkt_timebase = stream.time_base;
    // 硬解不用多线程解码器；软解按源分辨率给线程数（4K 用 2 线程只有 8 线程的三分之一吞吐）
    context->thread_count = hardware ? 1 : softwareDecodeThreads(sourceSize);
    context->max_pixels = kMaxBackdropFramePixels;
    detail::BufferRefPtr device;
    if (hardware)
    {
        AVBufferRef* rawDevice = nullptr;
        // 解码纹理只能带 D3D11_BIND_DECODER：再加 RENDER_TARGET 会让 CreateTexture2D 直接失败。
        // 视频处理器的输入视图接受解码器纹理，不需要别的标志。
        // 设备由本进程创建后注入 FFmpeg：FFmpeg 自建的设备拒绝共享纹理相关调用
        // （在其上 CreateTexture2D(SHARED_*) 与 QueryInterface(ID3D11Device1) 都会永久阻塞）。
        {
            Microsoft::WRL::ComPtr<ID3D11Device> ownDevice;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> ownContext;
            const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
            // 不带 VIDEO_SUPPORT：带该标志的设备拒绝创建 RENDER_TARGET + SHARED_*
            // 纹理（驱动直接阻塞）
            const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
            if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                                            &ownDevice, nullptr, &ownContext)))
            {
                qCInfo(lcVideoDecoder).noquote()
                    << QStringLiteral("injected device=%1 context=%2")
                           .arg(reinterpret_cast<quintptr>(ownDevice.Get()), 0, 16)
                           .arg(reinterpret_cast<quintptr>(ownContext.Get()), 0, 16);
                rawDevice = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
                if (rawDevice != nullptr)
                {
                    auto* hwContext = reinterpret_cast<AVHWDeviceContext*>(rawDevice->data);
                    auto* d3dContext = reinterpret_cast<AVD3D11VADeviceContext*>(hwContext->hwctx);
                    // VIDEO_SUPPORT 会关掉 D3D11 的默认多线程保护：不开回去的话，
                    // 从别的线程调用该设备（分配共享纹理等）会被驱动阻塞
                    {
                        Microsoft::WRL::ComPtr<ID3D10Multithread> multithread;
                        if (SUCCEEDED(ownContext.As(&multithread)))
                        {
                            multithread->SetMultithreadProtected(TRUE);
                        }
                    }
                    ownDevice.CopyTo(&d3dContext->device);
                    ownContext.CopyTo(&d3dContext->device_context);
                    if (av_hwdevice_ctx_init(rawDevice) < 0)
                    {
                        av_buffer_unref(&rawDevice);
                    }
                }
            }
        }
        if (rawDevice == nullptr)
        {
            // 注入失败时退回 FFmpeg 自建设备（共享纹理不可用，但像素路径照常工作）
            rc = av_hwdevice_ctx_create(&rawDevice, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0);
        }
        else
        {
            rc = 0;
        }
        device.reset(rawDevice);
        if (rc < 0 || rawDevice == nullptr)
        {
            setError(error, QStringLiteral("创建 D3D11VA 设备失败：%1").arg(avErrorString(rc)));
            return false;
        }
        context->hw_device_ctx = av_buffer_ref(device.get());
        if (context->hw_device_ctx == nullptr)
        {
            setError(error, QStringLiteral("引用 D3D11VA 设备失败"));
            return false;
        }
        context->get_format = &selectPixelFormat;
    }
    rc = avcodec_open2(context.get(), &decoder, nullptr);
    if (rc < 0)
    {
        setError(error, QStringLiteral("打开解码器失败：%1").arg(avErrorString(rc)));
        return false;
    }
    codec = std::move(context);
    hardwareDevice = std::move(device);
    hardwareActive = hardware;
    return true;
}

/// @brief 释放全部 FFmpeg 资源并复位状态；解码器先于设备上下文与封装释放。
void VideoDecoder::Impl::release()
{
    // 先放掉引用 D3D11 设备的对象（GPU 缩放器、软解缩放器），再放设备本身
    gpuScaler.reset();
    scaler.reset();
    codec.reset();
    hardwareDevice.reset();
    format.reset();
    packet.reset();
    decoded.reset();
    path.clear();
    streamIndex = -1;
    timeBase = AVRational{0, 1};
    startTimestamp = 0;
    sourceSize = QSize();
    averageFrameMs = kFallbackFrameDurationMs;
    hardwareActive = false;
    inputDrained = false;
    finished = false;
    restartPending = false;
    framesThisPass = 0;
    lastTimestampMs = -1;
    pendingFrame = false;
    pendingDurationMs = 0;
    pendingTimestampMs = 0;
    pendingLoopRestarted = false;
}

/**
 * @brief 解码状态机：取出下一帧到 `decoded`，必要时读包、冲刷或回到开头。
 * @param error 失败原因，可为 nullptr。
 * @return 取帧结果。
 */
}  // namespace my_dock::wallpaper::media
