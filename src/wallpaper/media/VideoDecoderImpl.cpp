/**
 * @file   VideoDecoderImpl.cpp
 * @brief  VideoDecoder::Impl 的实现：打开与释放、解码循环与取帧。
 *
 * @details
 * `Impl` 持有全部 FFmpeg 状态（格式上下文、解码器、帧队列、时间戳跟踪），打开路径与取帧路径
 * 共享这份状态：打开负责建立并配置它，取帧负责在它的基础上推进解码与产出图像，释放则统一收尾。
 *
 * @note 公开类 `VideoDecoder` 的入口在 `VideoDecoder.cpp`，它只做转发与参数校验。
 */
#include "wallpaper/media/VideoDecoderImpl.hpp"
#include "wallpaper/media/VideoDecoderSupport.hpp"

namespace my_dock::wallpaper::media
{
using namespace detail;

// ---- 打开与释放 ----

Q_LOGGING_CATEGORY(lcVideoDecoder, "mydock.wallpaper.media")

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

// ---- 解码循环与取帧 ----

/**
 * @brief 推进解码循环，直到拿到一帧或确定结果。
 * @param error 失败原因，可为 nullptr。
 * @return 取到帧、到达流末尾、需要回绕重播或解码失败；见 `Fetch`。
 * @note 解码错误按阈值计数：连续错误超过上限才判定失败，否则继续送包——个别坏包不该让整段
 *       视频黑屏。到了流末尾时：循环模式回绕到起点重播，不循环模式标记 `finished`。
 */
VideoDecoder::Impl::Fetch VideoDecoder::Impl::fetchFrame(QString* error)
{
    qint32 decodeErrors = 0;
    for (;;)
    {
        const qint32 rc = avcodec_receive_frame(codec.get(), decoded.get());
        if (rc >= 0)
        {
            ++framesThisPass;
            return Fetch::Frame;
        }
        if (rc == AVERROR_EOF)
        {
            if (!options.loop)
            {
                finished = true;
                return Fetch::End;
            }
            // 一遍里一帧都没解出来时不能无限回卷
            if (framesThisPass == 0)
            {
                setError(error, QStringLiteral("视频里没有可解码的帧"));
                return Fetch::Failed;
            }
            if (!restartStream(error))
            {
                return Fetch::Failed;
            }
            continue;
        }
        if (rc != AVERROR(EAGAIN) && ++decodeErrors > kMaxDecodeErrorsPerFrame)
        {
            setError(error, QStringLiteral("视频码流损坏：%1").arg(avErrorString(rc)));
            return Fetch::Failed;
        }
        if (!feedPacket(&decodeErrors, error))
        {
            return Fetch::Failed;
        }
    }
}

/**
 * @brief 读入一个视频包送进解码器；读完文件时送冲刷空包。
 * @param decodeErrors 本次取帧累计的解码错误数，送包出错时加一。
 * @param error 失败原因，可为 nullptr。
 * @return 可以继续取帧返回 true。
 * @note 读包出错（含截断）一律按文件结束处理，让已解出的部分仍能播放与循环。
 */
bool VideoDecoder::Impl::feedPacket(qint32* decodeErrors, QString* error)
{
    if (inputDrained)
    {
        // 已冲刷却仍要输入：再送一次空包，让解码器进入 EOF，交给 EOF 分支处理
        avcodec_send_packet(codec.get(), nullptr);
        return true;
    }
    for (qint32 packets = 0; packets < kMaxPacketsPerFrame; ++packets)
    {
        const qint32 readRc = av_read_frame(format.get(), packet.get());
        if (readRc < 0)
        {
            avcodec_send_packet(codec.get(), nullptr);
            inputDrained = true;
            return true;
        }
        if (packet->stream_index != streamIndex)
        {
            av_packet_unref(packet.get());
            continue;
        }
        const qint32 sendRc = avcodec_send_packet(codec.get(), packet.get());
        av_packet_unref(packet.get());
        if (sendRc < 0 && sendRc != AVERROR(EAGAIN) && sendRc != AVERROR_EOF &&
            ++(*decodeErrors) > kMaxDecodeErrorsPerFrame)
        {
            setError(error, QStringLiteral("视频码流损坏：%1").arg(avErrorString(sendRc)));
            return false;
        }
        return true;
    }
    setError(error, QStringLiteral("读取了过多无关数据包仍没有视频帧"));
    return false;
}

/**
 * @brief 回到视频开头：seek 到起点并清空解码器缓冲。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool VideoDecoder::Impl::restartStream(QString* error)
{
    qint32 rc =
        avformat_seek_file(format.get(), streamIndex, INT64_MIN, startTimestamp, startTimestamp, 0);
    if (rc < 0)
    {
        // 部分封装不支持按时间戳回退，退而按字节回到文件开头
        rc = av_seek_frame(format.get(), -1, 0, AVSEEK_FLAG_BYTE);
    }
    if (rc < 0)
    {
        setError(error, QStringLiteral("回到视频开头失败：%1").arg(avErrorString(rc)));
        return false;
    }
    avcodec_flush_buffers(codec.get());
    inputDrained = false;
    framesThisPass = 0;
    lastTimestampMs = -1;
    restartPending = true;
    return true;
}

/**
 * @brief 按帧时间戳填写待取帧的时间戳、显示时长与循环标记。
 * @param frame 解码帧（带时间戳与时长）。
 * @note 时长优先取帧自带的 duration，其次取与上一帧的时间戳差，最后按平均帧率；钳制到
 *       1..kMaxFrameDurationMs。
 */
void VideoDecoder::Impl::stampFrame(const AVFrame& frame)
{
    const qint64 pts =
        frame.best_effort_timestamp != AV_NOPTS_VALUE ? frame.best_effort_timestamp : frame.pts;
    qint64 timestampMs = 0;
    if (pts != AV_NOPTS_VALUE)
    {
        timestampMs =
            std::max<qint64>(0, av_rescale_q(pts - startTimestamp, timeBase, kMillisecondTimeBase));
    }
    else if (lastTimestampMs >= 0)
    {
        timestampMs = lastTimestampMs + averageFrameMs;
    }
    qint64 durationMs = averageFrameMs;
    if (frame.duration > 0)
    {
        durationMs = av_rescale_q(frame.duration, timeBase, kMillisecondTimeBase);
    }
    else if (lastTimestampMs >= 0 && timestampMs > lastTimestampMs)
    {
        durationMs = timestampMs - lastTimestampMs;
    }
    pendingDurationMs = std::clamp<qint64>(durationMs, 1, kMaxFrameDurationMs);
    pendingTimestampMs = timestampMs;
    pendingLoopRestarted = restartPending;
    restartPending = false;
    lastTimestampMs = timestampMs;
}

/**
 * @brief 只解码推进到下一帧：取帧、必要时重开软解，并记录待取帧的时间信息。
 * @param error 失败原因，可为 nullptr。
 * @return 取到一帧返回 true；播完（不循环）或出错返回 false。
 * @note 本函数不做缩放与回读，因此「按墙钟跳帧」时被跳过的帧几乎不花钱（实测 0.24ms/帧）。
 */
bool VideoDecoder::Impl::advanceFrame(QString* error)
{
    if (!format || !codec)
    {
        setError(error, QStringLiteral("视频未打开"));
        return false;
    }
    if (finished)
    {
        return false;
    }
    for (qint32 attempt = 0; attempt < 2; ++attempt)
    {
        if (fetchFrame(error) != Fetch::Frame)
        {
            return false;
        }
        // FFmpeg 可能自行从硬解退回软解（get_format 拒绝了 d3d11）。这种上下文是用
        // thread_count = 1 打开的，继续用会退化成单线程软解，必须重开一次才能用上
        // softwareDecodeThreads() 给的线程数
        if (hardwareActive && decoded->format != AV_PIX_FMT_D3D11)
        {
            qCInfo(lcVideoDecoder) << "hardware decode fell back to software, reopening";
            gpuScaler.reset();
            const QString reopenPath = path;
            if (!openFile(reopenPath, false, error))
            {
                return false;
            }
            continue;
        }
        stampFrame(*decoded);
        pendingFrame = true;
        return true;
    }
    return false;
}

/**
 * @brief 把待取帧缩放并回读成图像；GPU 缩放不可用时重开为软解。
 * @param out 成功时写入输出帧（图像 + 时间信息）。
 * @param blocking true：同步等到这一帧的图；false：非阻塞，晚一拍出图。
 * @param error 失败原因，可为 nullptr。
 * @param presentTarget 非空时把缩放结果直接写进这块纹理（硬解路径），不回读。
 * @return 取图结果。
 */
VideoDecoder::Impl::Take VideoDecoder::Impl::takePendingImage(DecodedFrame* out, bool blocking,
                                                              QString* error,
                                                              ID3D11Texture2D* presentTarget)
{
    if (!pendingFrame)
    {
        setError(error, QStringLiteral("还没有解码出可取的帧"));
        return Take::Fail;
    }
    QString scaleError;
    // 本帧的时间信息：非阻塞回读会晚一拍出图，元数据必须与真正读出来的那张图配对
    DecodedFrame current;
    current.durationMs = pendingDurationMs;
    current.timestampMs = pendingTimestampMs;
    current.loopRestarted = pendingLoopRestarted;

    // 硬解帧不再回读到系统内存再用 swscale（4K 源的 NV12→BGRA 转换比软解还慢），
    // 而是交给视频处理器在 GPU 上缩放到目标尺寸，只回读目标尺寸的像素
    if (hardwareActive)
    {
        detail::D3d11FrameScaler::ScaleRequest request;
        request.hardwareDevice = hardwareDevice.get();
        request.frame = decoded.get();
        request.target = options.targetSize;
        request.blocking = blocking;
        request.presentTarget = presentTarget;
        detail::D3d11FrameScaler::ScaleResult scaled;
        const detail::ScalerStatus status = gpuScaler.convert(request, &scaled);
        scaleError = scaled.error;
        const qint32 framesBehind = scaled.framesBehind;
        out->image = std::move(scaled.image);
        if (status == detail::ScalerStatus::Pending)
        {
            // 这一帧已经提交给 GPU：记下它的时间信息，等下一拍读到图时配回去。
            // 本拍不出图（丢帧），但解码帧不算「待取」，避免调用方反复重试同一帧
            submittedFrame = current;
            hasSubmittedFrame = true;
            pendingFrame = false;
            return Take::NotReady;
        }
        if (status == detail::ScalerStatus::Failed)
        {
            pendingFrame = false;
            // 视频处理器用不了（驱动不支持该格式 / 设备不匹配）：重开为软解，软解线程数按源
            // 分辨率给；同时放掉已缓存的视频处理器与回读纹理。这一帧丢弃，调用方可以再推进一次
            qCWarning(lcVideoDecoder) << "gpu scaling failed, reopening in software:" << scaleError;
            gpuScaler.reset();
            const QString reopenPath = path;
            if (!openFile(reopenPath, false, error))
            {
                return Take::Fail;
            }
            return Take::Retry;
        }
        // 读到的是「上一拍提交」的那张图：时间信息取提交时记下的那一帧
        if (framesBehind > 0 && hasSubmittedFrame)
        {
            out->durationMs = submittedFrame.durationMs;
            out->timestampMs = submittedFrame.timestampMs;
            out->loopRestarted = submittedFrame.loopRestarted;
        }
        else
        {
            out->durationMs = current.durationMs;
            out->timestampMs = current.timestampMs;
            out->loopRestarted = current.loopRestarted;
        }
        submittedFrame = current;
        hasSubmittedFrame = true;
        pendingFrame = false;
        return Take::Frame;
    }
    if (!scaler.convert(decoded.get(), options.targetSize, &out->image, &scaleError))
    {
        pendingFrame = false;
        setError(error, scaleError);
        return Take::Fail;
    }
    out->durationMs = current.durationMs;
    out->timestampMs = current.timestampMs;
    out->loopRestarted = current.loopRestarted;
    pendingFrame = false;
    return Take::Frame;
}

/**
 * @brief 取一帧并转换成输出；GPU 缩放不可用时改用软解重新打开再取。
 * @param error 失败原因，可为 nullptr。
 * @return 输出帧；播完（不循环）或出错时返回 nullopt。
 * @note 等价于「advance() + takePending()」，保留给「一次要一帧」的调用方。
 */
std::optional<DecodedFrame> VideoDecoder::Impl::pull(QString* error)
{
    if (!format || !codec)
    {
        setError(error, QStringLiteral("视频未打开"));
        return std::nullopt;
    }
    if (finished)
    {
        return std::nullopt;
    }
    for (qint32 attempt = 0; attempt < 2; ++attempt)
    {
        if (!advanceFrame(error))
        {
            return std::nullopt;
        }
        DecodedFrame out;
        const Take outcome = takePendingImage(&out, true, error);
        if (outcome == Take::Frame)
        {
            return out;
        }
        if (outcome == Take::Fail)
        {
            return std::nullopt;
        }
        // Retry：已重开为软解，这一帧丢了，再解一次
    }
    return std::nullopt;
}
}  // namespace my_dock::wallpaper::media
