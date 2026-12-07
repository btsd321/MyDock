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

#include "wallpaper/WallpaperTypes.hpp"
#include "wallpaper/media/D3d11FrameScaler.hpp"
#include "wallpaper/media/FfmpegHandles.hpp"
#include "wallpaper/media/FfmpegUtils.hpp"
#include "wallpaper/media/FrameScaler.hpp"
#include "wallpaper/media/VideoDecoder.hpp"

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
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcVideoDecoder, "mydock.wallpaper.media")

using detail::avErrorString;
using detail::isFrameSizeValid;
using detail::setError;

/// 打开时的探测字节上限：防止恶意文件让 avformat 无限读取。
constexpr qint64 kProbeSizeBytes = qint64{8} * 1024 * 1024;

/// 打开时的流分析时长上限（微秒）。
constexpr qint64 kAnalyzeDurationUs = 3000000;

/// 封装里允许的最大流数：壁纸视频通常只有一路视频加一路音频。
constexpr qint32 kMaxStreams = 32;

/// 取一帧期间最多读取的数据包数：防止只有无关流的文件让 nextFrame 长时间不返回。
constexpr qint32 kMaxPacketsPerFrame = 8192;

/// 取一帧期间允许出现的解码错误次数，超过即判定码流损坏。
constexpr qint32 kMaxDecodeErrorsPerFrame = 64;

/// 单帧显示时长上限（毫秒）：恶意时间戳不能让播放线程睡死。
constexpr qint64 kMaxFrameDurationMs = 1000;

/// 时间戳缺失、无法推导时长时的兜底（约 30 fps）。
constexpr qint64 kFallbackFrameDurationMs = 33;

/// 毫秒时间基。
constexpr AVRational kMillisecondTimeBase{1, 1000};

/**
 * @brief 判断封装格式是不是静态图片（image2 / *_pipe），它们带「视频流」但不是视频。
 * @param name 解复用器名，可为 nullptr。
 * @return 是静态图片格式返回 true。
 */
bool isStillImageFormat(const char* name)
{
    const QByteArray format(name != nullptr ? name : "");
    return format.startsWith("image2") || format.endsWith("_pipe");
}

/**
 * @brief 判断解码器是否支持以设备上下文方式使用 D3D11VA。
 * @param decoder 解码器。
 * @return 支持返回 true。
 */
bool supportsD3d11(const AVCodec& decoder)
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
void configureFfmpegLogging()
{
    static const bool configured = []
    {
        av_log_set_level(AV_LOG_ERROR);
        return true;
    }();
    Q_UNUSED(configured);
}
}  // namespace

/**
 * @brief FFmpeg 状态：句柄、解码状态机与缩放器。
 */
struct VideoDecoder::Impl
{
    /// @brief 取帧结果。
    enum class Fetch : qint32
    {
        Frame,  ///< `decoded` 里有一帧
        End,    ///< 不循环且已到结尾
        Failed  ///< 出错，原因已写入 error
    };

    /// @brief 取图结果。
    enum class Take : qint32
    {
        Frame,     ///< 成功，`out` 里有一帧图像
        NotReady,  ///< 回读还没完成（不阻塞）：解码帧留着，下一拍再试
        Retry,     ///< 缩放失败已重开为软解：这一帧丢了，调用方可以再推进一次
        Fail       ///< 出错（或当前没有待取帧），原因已写入 error
    };

    Options options;                      ///< 打开参数（targetSize 随 setTargetSize 更新）
    QString path;                         ///< 当前文件路径，硬解回传失败改用软解时重新打开
    detail::FormatContextPtr format;      ///< 封装上下文
    detail::CodecContextPtr codec;        ///< 解码器上下文
    detail::BufferRefPtr hardwareDevice;  ///< D3D11VA 设备上下文（软解时为空）
    detail::PacketPtr packet;             ///< 复用的数据包
    detail::FramePtr decoded;             ///< 解码输出，硬解时是 GPU 帧
    detail::D3d11FrameScaler gpuScaler;   ///< 硬解帧的 GPU 缩放与回读
    detail::FrameScaler scaler;           ///< 软解帧的 cover 裁切与缩放
    qint32 streamIndex{-1};               ///< 视频流下标
    AVRational timeBase{0, 1};            ///< 视频流时间基
    qint64 startTimestamp{0};             ///< 视频流起点时间戳（流时间基单位）
    QSize sourceSize;                     ///< 源视频像素尺寸
    qint64 averageFrameMs{kFallbackFrameDurationMs};  ///< 按平均帧率推导的帧间隔
    bool hardwareActive{false};                       ///< 解码器是否挂了 D3D11VA 设备
    bool inputDrained{false};                         ///< 已向解码器送入冲刷空包
    bool finished{false};                             ///< 不循环模式已播完
    bool restartPending{false};                       ///< 下一帧是回到开头后的第一帧
    qint64 framesThisPass{0};                         ///< 当前这一遍取出的帧数
    qint64 lastTimestampMs{-1};                       ///< 当前这一遍上一帧的时间戳（毫秒）
    bool pendingFrame{false};                         ///< decoded 里是否有一帧已解码、待取图
    /// 上一拍提交给缩放器那一帧的时间信息（非阻塞回读晚一拍出图，元数据要跟着图走）
    DecodedFrame submittedFrame;
    bool hasSubmittedFrame{false};
    qint64 pendingDurationMs{0};       ///< 待取帧的显示时长（毫秒）
    qint64 pendingTimestampMs{0};      ///< 待取帧的时间戳（毫秒）
    bool pendingLoopRestarted{false};  ///< 待取帧是否是回到开头后的第一帧

    bool openFile(const QString& filePath, bool useHardware, QString* error);
    bool openInput(const QString& filePath, QString* error);
    bool selectStream(QString* error);
    bool openCodec(const AVStream& stream, bool useHardware, QString* error);
    bool createCodec(const AVStream& stream, const AVCodec& decoder, bool hardware, QString* error);
    void release();
    Fetch fetchFrame(QString* error);
    bool feedPacket(qint32* decodeErrors, QString* error);
    bool restartStream(QString* error);
    void stampFrame(const AVFrame& frame);
    bool advanceFrame(QString* error);
    /**
     * @brief 把待取帧缩放并回读成图像。
     * @param out 成功时写入输出帧（图像 + 时间信息）。
     * @param blocking true：同步等到这一帧的图（同步取帧接口用）；false：非阻塞，晚一拍出图。
     * @param error 失败原因，可为 nullptr。
     * @return 取图结果。
     */
    Take takePendingImage(DecodedFrame* out, bool blocking, QString* error,
                          ID3D11Texture2D* presentTarget = nullptr);
    std::optional<DecodedFrame> pull(QString* error);
};

/**
 * @brief 打开文件：校验、建封装与解码器、分配复用的包与帧。
 * @param filePath 文件路径。
 * @param useHardware 是否尝试 D3D11VA。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；失败时全部资源已释放。
 */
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
 * @param error 失败原因，可为 nullptr。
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
    // 只从 hwdevice 上下文取：缩放器缓存的那份在解码器重开后可能悬空
    if (!m_impl->hardwareDevice)
    {
        qCInfo(lcVideoDecoder) << "hardwareDevice: no hwdevice";
        return nullptr;
    }
    auto* hwDeviceContext = reinterpret_cast<AVHWDeviceContext*>(m_impl->hardwareDevice->data);
    auto* context = hwDeviceContext != nullptr
                        ? reinterpret_cast<AVD3D11VADeviceContext*>(hwDeviceContext->hwctx)
                        : nullptr;
    qCInfo(lcVideoDecoder).noquote()
        << QStringLiteral("hardwareDevice: hwdevice=%1 device=%2 context=%3")
               .arg(reinterpret_cast<quintptr>(m_impl->hardwareDevice.get()), 0, 16)
               .arg(context != nullptr ? reinterpret_cast<quintptr>(context->device) : 0, 0, 16)
               .arg(context != nullptr && context->device_context != nullptr
                        ? reinterpret_cast<quintptr>(context->device_context)
                        : 0,
                    0, 16);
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
