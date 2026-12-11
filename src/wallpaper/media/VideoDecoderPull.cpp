/**
 * @file   VideoDecoderPull.cpp
 * @brief  VideoDecoder 的取帧路径：排空解码器、读包喂入、循环重启、时间戳与取图。
 *
 * @note 本文件按职责承载 `VideoDecoder::Impl` 的一部分方法（打开路径 / 取帧路径），而不是独立协作类：
 *       `Impl` 的状态（解码器、格式上下文、缩放器）被两条路径共享，抽成两个类会把同一份状态
 *       复制两份。文件头因此说明这份拆分是按职责分文件而非按 TU 切类，后续若要再降行数，
 *       应优先把「硬解建链」抽成独立协作类。
 */
#include "wallpaper/media/VideoDecoderImpl.hpp"

namespace my_dock::wallpaper::media
{
#include "wallpaper/media/VideoDecoderSupport.hpp"

using namespace detail;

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
