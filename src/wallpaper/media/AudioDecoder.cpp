/**
 * @file   AudioDecoder.cpp
 * @brief  循环音频解码实现（判据与生命周期见头文件）。
 *
 * @details
 * 解码循环是一个「按需推进」的状态机：`nextChunk()` 反复
 * `avcodec_receive_frame()`，拿不到帧就 `av_read_frame()` 喂包；读到文件尾先
 * `avcodec_send_packet(nullptr)` 冲干解码器，再冲干重采样器取出滤波延迟里的尾巴，
 * 最后按 `Options::loop` 决定 seek 回 0 还是结束。这样就不需要把「部分帧」留到下一次调用，
 * 链路简单、不会有跨帧越界。
 *
 * 循环点：回到开头时给第一段加 3ms 淡入，消掉接缝处的爆音。
 *
 * 输入加固：壁纸文件来自创意工坊，是不可信输入。打开时与 `VideoDecoder` 保持同一套约束——
 * 限制 probe 大小 / 分析时长 / 流数，路径加 `file:` 前缀并把协议白名单收成只允许本地文件，
 * 取一段期间的包扫描次数也有上限。
 */
#include <QLoggingCategory>
#include <algorithm>
#include <cmath>
#include <cstring>

#include "wallpaper/common/media/FfmpegHandles.hpp"
#include "wallpaper/common/media/FfmpegUtils.hpp"
#include "wallpaper/media/AudioDecoder.hpp"

extern "C"
{
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
}

namespace my_dock::wallpaper::media
{
namespace
{
Q_LOGGING_CATEGORY(lcAudioDecoder, "mydock.wallpaper.audio")

/// 循环点淡入的时长（秒）：3ms 足够消掉阶跃，又不会被听成「渐强」。
constexpr qreal kLoopFadeInSeconds = 0.003;

/// 打开时的 probe 大小上限（字节），与 `VideoDecoder` 一致。
constexpr qint64 kProbeSizeBytes = qint64{8} * 1024 * 1024;

/// 打开时的流分析时长上限（微秒）。
constexpr qint64 kAnalyzeDurationUs = 3000000;

/// 封装里允许的最大流数。
constexpr qint32 kMaxStreams = 32;

/// 取一段音频期间允许扫描的包数：防止损坏 / 恶意文件让一次调用扫穿整个文件。
constexpr qint32 kMaxPacketsPerChunk = 8192;
}  // namespace

/**
 * @brief `AudioDecoder` 的实现：FFmpeg 上下文与解码状态。
 */
struct AudioDecoder::Impl
{
    /**
     * @brief 回到文件开头并清掉解码器 / 重采样器的残留。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool restart(QString* error);

    /**
     * @brief 把重采样器里因滤波延迟积压的尾巴取出来。
     * @param error 失败原因，可为 nullptr。
     * @return 取到数据返回一段音频；没有积压返回 `nullopt`。
     * @note 输入输出采样率不同时 swr 会缓存一部分样本，不冲干就会在每遍循环/结束时丢掉尾巴，
     *       比滤波延迟还短的片段甚至会一个采样都产不出来。
     */
    std::optional<AudioChunk> takeResamplerTail(QString* error);

    /**
     * @brief 确保重采样器与这一帧的格式匹配，不匹配就重建。
     * @param frame 刚解码出来的一帧。
     * @param error 失败原因，可为 nullptr。
     * @return 成功（含无需重建）返回 true。
     * @note 显式 SBR（HE-AAC 采样率翻倍）、中途换声道布局这类流会让帧参数与打开时的配置不同，
     *       继续用旧配置会把数据解释成别的格式（音调错乱甚至读到不存在的平面）。
     */
    bool ensureResamplerForFrame(const AVFrame& frame, QString* error);

    detail::FormatContextPtr format;  ///< 封装上下文
    detail::CodecContextPtr codec;    ///< 解码器上下文
    detail::FramePtr frame;           ///< 解码出的帧
    detail::PacketPtr packet;         ///< 读到的包
    detail::SwrContextPtr resampler;  ///< 重采样上下文（→ float32 交织）
    AVChannelLayout inLayout{};       ///< 当前重采样器配置的输入声道布局
    qint32 inFormat{-1};              ///< 当前配置的输入采样格式
    qint32 inRate{0};                 ///< 当前配置的输入采样率
    qint32 streamIndex{-1};           ///< 音轨下标
    qint32 outRate{0};                ///< 输出采样率
    qint32 outChannels{0};            ///< 输出声道数
    bool loop{true};                  ///< 到结尾是否回到开头
    bool havePacket{false};           ///< packet 里是否有一个待送的包
    bool inputExhausted{false};       ///< 是否已读到文件尾
    bool flushSent{false};            ///< 是否已成功送出 flush 包（EAGAIN 时要重送）
    bool loopRestartPending{false};   ///< 下一段是否需要加淡入
    qint64 durationMs{0};             ///< 音频总时长
    qint64 positionSamples{0};        ///< 已产出多少采样（帧数），用于报位置
    qint64 producedSinceRestart{0};   ///< 本遍已产出的采样数：用来发现「空音轨」并结束
    QByteArray output;                ///< 重采样输出暂存（复用，避免每段分配）
};

bool AudioDecoder::Impl::restart(QString* error)
{
    if (format == nullptr || codec == nullptr || streamIndex < 0)
    {
        detail::setError(error, QStringLiteral("音频解码器未打开"));
        return false;
    }
    int seekResult = avformat_seek_file(format.get(), streamIndex, INT64_MIN, 0, INT64_MAX, 0);
    if (seekResult < 0)
    {
        seekResult = av_seek_frame(format.get(), streamIndex, 0, AVSEEK_FLAG_BACKWARD);
    }
    if (seekResult < 0)
    {
        detail::setError(
            error, QStringLiteral("音频回到开头失败：%1").arg(detail::avErrorString(seekResult)));
        return false;
    }
    avcodec_flush_buffers(codec.get());
    if (resampler != nullptr)
    {
        // 丢掉重采样器里可能残留的尾部样本，保证每遍从同一起点开始
        swr_close(resampler.get());
        swr_init(resampler.get());
    }
    if (packet != nullptr)
    {
        av_packet_unref(packet.get());
    }
    if (frame != nullptr)
    {
        av_frame_unref(frame.get());
    }
    havePacket = false;
    inputExhausted = false;
    flushSent = false;
    positionSamples = 0;
    producedSinceRestart = 0;
    loopRestartPending = true;
    return true;
}

std::optional<AudioChunk> AudioDecoder::Impl::takeResamplerTail(QString* error)
{
    if (resampler == nullptr || outChannels <= 0)
    {
        return std::nullopt;
    }
    const qint32 tailOut = swr_get_out_samples(resampler.get(), 0);
    if (tailOut <= 0)
    {
        return std::nullopt;
    }
    const qsizetype bytesPerFrame =
        static_cast<qsizetype>(outChannels) * static_cast<qsizetype>(sizeof(float));
    const qsizetype capacity = static_cast<qsizetype>(tailOut) * bytesPerFrame;
    if (output.size() < capacity)
    {
        output.resize(capacity);
    }
    quint8* outputPointer = reinterpret_cast<quint8*>(output.data());
    const qint32 produced = swr_convert(resampler.get(), &outputPointer, tailOut, nullptr, 0);
    if (produced < 0)
    {
        detail::setError(
            error, QStringLiteral("冲干音频重采样器失败：%1").arg(detail::avErrorString(produced)));
        return std::nullopt;
    }
    if (produced == 0)
    {
        return std::nullopt;
    }
    AudioChunk chunk;
    chunk.frames = produced;
    chunk.positionMs = positionSamples * 1000 / std::max<qint32>(1, outRate);
    chunk.samples = output.left(static_cast<qsizetype>(produced) * bytesPerFrame);
    positionSamples += produced;
    producedSinceRestart += produced;
    return chunk;
}

bool AudioDecoder::Impl::ensureResamplerForFrame(const AVFrame& sourceFrame, QString* error)
{
    if (resampler == nullptr || outChannels <= 0 || outRate <= 0)
    {
        detail::setError(error, QStringLiteral("音频重采样器未就绪"));
        return false;
    }
    const qint32 frameRate = sourceFrame.sample_rate > 0 ? sourceFrame.sample_rate : inRate;
    const bool sameFormat = sourceFrame.format == inFormat;
    const bool sameRate = frameRate == inRate;
    const bool sameLayout = sourceFrame.ch_layout.nb_channels <= 0 ||
                            av_channel_layout_compare(&sourceFrame.ch_layout, &inLayout) == 0;
    if (sameFormat && sameRate && sameLayout)
    {
        return true;
    }

    // 帧参数变了：按新参数重建（重建会丢掉重采样器里积压的样本，属于可接受的降级）
    AVChannelLayout frameLayout{};
    if (sourceFrame.ch_layout.nb_channels > 0)
    {
        av_channel_layout_copy(&frameLayout, &sourceFrame.ch_layout);
    }
    else
    {
        av_channel_layout_default(&frameLayout,
                                  inLayout.nb_channels > 0 ? inLayout.nb_channels : 1);
    }
    AVChannelLayout outputLayout{};
    av_channel_layout_default(&outputLayout, outChannels);
    SwrContext* rawResampler = nullptr;
    int result =
        swr_alloc_set_opts2(&rawResampler, &outputLayout, AV_SAMPLE_FMT_FLT, outRate, &frameLayout,
                            static_cast<AVSampleFormat>(sourceFrame.format), frameRate, 0, nullptr);
    av_channel_layout_uninit(&outputLayout);
    if (result < 0 || rawResampler == nullptr)
    {
        av_channel_layout_uninit(&frameLayout);
        detail::setError(
            error, QStringLiteral("重建音频重采样器失败：%1").arg(detail::avErrorString(result)));
        return false;
    }
    resampler.reset(rawResampler);
    result = swr_init(resampler.get());
    if (result < 0)
    {
        av_channel_layout_uninit(&frameLayout);
        detail::setError(
            error, QStringLiteral("初始化音频重采样器失败：%1").arg(detail::avErrorString(result)));
        return false;
    }
    av_channel_layout_uninit(&inLayout);
    inLayout = frameLayout;
    inFormat = sourceFrame.format;
    inRate = frameRate;
    qCInfo(lcAudioDecoder) << "audio stream format changed, resampler rebuilt:" << inRate << "Hz"
                           << inLayout.nb_channels << "ch";
    return true;
}
/**
 * @brief 构造解码器：只建一个空实现，不做任何 FFmpeg 调用。
 */
AudioDecoder::AudioDecoder() : m_impl(std::make_unique<Impl>())
{
}

/**
 * @brief 析构：`Impl` 的成员按 RAII 释放 FFmpeg 句柄。
 */
AudioDecoder::~AudioDecoder() = default;

/**
 * @brief 移动构造：被移动走的一方之后可以重新 `open()`（`open()` 会补建实现）。
 * @param other 源对象。
 */
AudioDecoder::AudioDecoder(AudioDecoder&&) noexcept = default;

/**
 * @brief 移动赋值：同上，目标对象原有的实现被释放。
 * @param other 源对象。
 * @return 自身引用。
 */
AudioDecoder& AudioDecoder::operator=(AudioDecoder&&) noexcept = default;

/**
 * @brief 打开文件的音轨并按设备格式重采样。
 * @param path 文件绝对路径。
 * @param options 输出格式与循环策略。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool AudioDecoder::open(const QString& path, const Options& options, QString* error)
{
    // 被移动走的实例重新建状态，仍可再次 open（与 VideoDecoder 一致）
    if (m_impl == nullptr)
    {
        m_impl = std::make_unique<Impl>();
    }
    close();
    if (path.trimmed().isEmpty())
    {
        detail::setError(error, QStringLiteral("音频来源为空"));
        return false;
    }
    if (options.sampleRate <= 0 || options.channels <= 0)
    {
        detail::setError(error, QStringLiteral("音频输出格式非法"));
        return false;
    }

    // 不可信输入：与 VideoDecoder 同一套约束（probe 上限、分析时长、流数、协议白名单）
    AVFormatContext* rawFormat = avformat_alloc_context();
    if (rawFormat == nullptr)
    {
        detail::setError(error, QStringLiteral("分配音频封装上下文失败"));
        return false;
    }
    rawFormat->probesize = kProbeSizeBytes;
    rawFormat->max_analyze_duration = kAnalyzeDurationUs;
    rawFormat->max_streams = kMaxStreams;
    // 显式 file: 前缀 + 协议白名单：路径不会被当成 URL，嵌套打开也只能读本地文件
    const QByteArray url = QByteArrayLiteral("file:") + path.toUtf8();
    AVDictionary* openOptions = nullptr;
    av_dict_set(&openOptions, "protocol_whitelist", "file", 0);
    // 失败时 avformat_open_input 会释放 raw 并置空
    int result = avformat_open_input(&rawFormat, url.constData(), nullptr, &openOptions);
    av_dict_free(&openOptions);
    if (result < 0 || rawFormat == nullptr)
    {
        detail::setError(error,
                         QStringLiteral("打开音频文件失败：%1").arg(detail::avErrorString(result)));
        return false;
    }
    m_impl->format.reset(rawFormat);

    result = avformat_find_stream_info(rawFormat, nullptr);
    if (result < 0)
    {
        detail::setError(
            error, QStringLiteral("读取音频流信息失败：%1").arg(detail::avErrorString(result)));
        close();
        return false;
    }

    m_impl->streamIndex = av_find_best_stream(rawFormat, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (m_impl->streamIndex < 0)
    {
        // 很多壁纸本身没有音轨：这是正常情况，不是错误（调用方按「没有声音」降级处理）
        detail::setError(error, QStringLiteral("文件没有音轨"));
        close();
        return false;
    }

    const AVStream* stream = rawFormat->streams[m_impl->streamIndex];
    const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
    if (decoder == nullptr)
    {
        detail::setError(error, QStringLiteral("没有可用的音频解码器"));
        close();
        return false;
    }
    m_impl->codec.reset(avcodec_alloc_context3(decoder));
    if (m_impl->codec == nullptr)
    {
        detail::setError(error, QStringLiteral("分配音频解码器失败"));
        close();
        return false;
    }
    result = avcodec_parameters_to_context(m_impl->codec.get(), stream->codecpar);
    if (result < 0)
    {
        detail::setError(
            error, QStringLiteral("复制音频解码参数失败：%1").arg(detail::avErrorString(result)));
        close();
        return false;
    }
    result = avcodec_open2(m_impl->codec.get(), decoder, nullptr);
    if (result < 0)
    {
        detail::setError(
            error, QStringLiteral("打开音频解码器失败：%1").arg(detail::avErrorString(result)));
        close();
        return false;
    }

    // 重采样到设备混音格式：输入用解码器给出的布局 / 格式 / 采样率，输出固定 float32 交织
    AVChannelLayout inputLayout{};
    if (m_impl->codec->ch_layout.nb_channels > 0)
    {
        av_channel_layout_copy(&inputLayout, &m_impl->codec->ch_layout);
    }
    else
    {
        av_channel_layout_default(&inputLayout, 1);
    }
    AVChannelLayout outputLayout{};
    av_channel_layout_default(&outputLayout, options.channels);

    SwrContext* rawResampler = nullptr;
    result = swr_alloc_set_opts2(&rawResampler, &outputLayout, AV_SAMPLE_FMT_FLT,
                                 options.sampleRate, &inputLayout, m_impl->codec->sample_fmt,
                                 m_impl->codec->sample_rate, 0, nullptr);
    if (result >= 0 && rawResampler != nullptr)
    {
        // 记下初始的输入配置：解码过程中帧参数变化时据此判断要不要重建重采样器
        av_channel_layout_uninit(&m_impl->inLayout);
        av_channel_layout_copy(&m_impl->inLayout, &inputLayout);
        m_impl->inFormat = m_impl->codec->sample_fmt;
        m_impl->inRate = m_impl->codec->sample_rate;
    }
    av_channel_layout_uninit(&inputLayout);
    av_channel_layout_uninit(&outputLayout);
    if (result < 0 || rawResampler == nullptr)
    {
        detail::setError(
            error, QStringLiteral("创建音频重采样器失败：%1").arg(detail::avErrorString(result)));
        close();
        return false;
    }
    m_impl->resampler.reset(rawResampler);
    result = swr_init(m_impl->resampler.get());
    if (result < 0)
    {
        detail::setError(
            error, QStringLiteral("初始化音频重采样器失败：%1").arg(detail::avErrorString(result)));
        close();
        return false;
    }

    m_impl->frame.reset(av_frame_alloc());
    m_impl->packet.reset(av_packet_alloc());
    if (m_impl->frame == nullptr || m_impl->packet == nullptr)
    {
        detail::setError(error, QStringLiteral("分配音频帧 / 包失败"));
        close();
        return false;
    }

    m_impl->outRate = options.sampleRate;
    m_impl->outChannels = options.channels;
    m_impl->loop = options.loop;
    m_impl->positionSamples = 0;
    m_impl->producedSinceRestart = 0;
    m_impl->havePacket = false;
    m_impl->inputExhausted = false;
    m_impl->flushSent = false;
    m_impl->loopRestartPending = true;  // 第一段也做淡入：避免从 0 突然起音
    if (stream->duration > 0)
    {
        m_impl->durationMs = av_rescale_q(stream->duration, stream->time_base, AVRational{1, 1000});
    }
    else if (rawFormat->duration > 0)
    {
        m_impl->durationMs = rawFormat->duration * 1000 / AV_TIME_BASE;
    }
    else
    {
        m_impl->durationMs = 0;
    }
    qCInfo(lcAudioDecoder) << "audio opened:" << path << m_impl->outRate << "Hz"
                           << m_impl->outChannels << "ch, duration" << m_impl->durationMs << "ms";
    return true;
}

/**
 * @brief 关闭并释放全部 FFmpeg 资源。
 */
void AudioDecoder::close()
{
    if (m_impl == nullptr)
    {
        return;
    }
    m_impl->resampler.reset();
    av_channel_layout_uninit(&m_impl->inLayout);
    m_impl->inFormat = -1;
    m_impl->inRate = 0;
    m_impl->frame.reset();
    m_impl->packet.reset();
    m_impl->codec.reset();
    m_impl->format.reset();
    m_impl->streamIndex = -1;
    m_impl->havePacket = false;
    m_impl->inputExhausted = false;
    m_impl->flushSent = false;
    m_impl->loopRestartPending = false;
    m_impl->durationMs = 0;
    m_impl->positionSamples = 0;
    m_impl->producedSinceRestart = 0;
    m_impl->outRate = 0;
    m_impl->outChannels = 0;
    m_impl->output.clear();
}

/**
 * @brief 是否已打开。
 * @return 封装、解码器与重采样器都在返回 true。
 */
bool AudioDecoder::isOpen() const
{
    return m_impl != nullptr && m_impl->format != nullptr && m_impl->codec != nullptr &&
           m_impl->resampler != nullptr;
}

/**
 * @brief 音频总时长。
 * @return 毫秒；未打开时为 0。
 */
qint64 AudioDecoder::durationMs() const
{
    return m_impl != nullptr ? m_impl->durationMs : 0;
}

/**
 * @brief 解码下一段。
 * @param error 失败原因，可为 nullptr。
 * @return 一段音频；`loop = false` 且已到结尾或出错返回 `nullopt`。
 */
std::optional<AudioChunk> AudioDecoder::nextChunk(QString* error)
{
    if (!isOpen())
    {
        detail::setError(error, QStringLiteral("音频解码器未打开"));
        return std::nullopt;
    }

    qint32 scanned = 0;
    for (;;)
    {
        // 1) 先取已解码的帧
        const int received = avcodec_receive_frame(m_impl->codec.get(), m_impl->frame.get());
        if (received == 0)
        {
            const qint32 inputSamples = m_impl->frame->nb_samples;
            if (inputSamples <= 0)
            {
                av_frame_unref(m_impl->frame.get());
                continue;
            }
            // 流中途换格式（显式 SBR、换声道布局）：先让重采样器对齐这一帧的参数
            if (!m_impl->ensureResamplerForFrame(*m_impl->frame, error))
            {
                av_frame_unref(m_impl->frame.get());
                return std::nullopt;
            }
            const qint32 maxOutput = swr_get_out_samples(m_impl->resampler.get(), inputSamples);
            const qsizetype bytesPerFrame =
                static_cast<qsizetype>(m_impl->outChannels) * static_cast<qsizetype>(sizeof(float));
            const qsizetype capacity =
                static_cast<qsizetype>(std::max<qint32>(1, maxOutput)) * bytesPerFrame;
            if (m_impl->output.size() < capacity)
            {
                m_impl->output.resize(capacity);
            }
            quint8* outputPointer = reinterpret_cast<quint8*>(m_impl->output.data());
            const quint8* const* inputData =
                reinterpret_cast<const quint8* const*>(m_impl->frame->extended_data);
            const int produced =
                swr_convert(m_impl->resampler.get(), &outputPointer, std::max<qint32>(1, maxOutput),
                            inputData, inputSamples);
            av_frame_unref(m_impl->frame.get());
            if (produced < 0)
            {
                detail::setError(
                    error,
                    QStringLiteral("音频重采样失败：%1").arg(detail::avErrorString(produced)));
                return std::nullopt;
            }
            if (produced == 0)
            {
                continue;
            }

            AudioChunk chunk;
            chunk.frames = produced;
            chunk.positionMs = m_impl->positionSamples * 1000 / m_impl->outRate;
            chunk.loopRestarted = m_impl->loopRestartPending;
            chunk.samples = m_impl->output.left(static_cast<qsizetype>(produced) * bytesPerFrame);
            m_impl->positionSamples += produced;
            m_impl->producedSinceRestart += produced;
            if (m_impl->loopRestartPending)
            {
                // 循环 / 起播的第一段加 3ms 淡入，消掉接缝处的爆音
                const qint32 fadeFrames = std::min<qint32>(
                    produced, static_cast<qint32>(m_impl->outRate * kLoopFadeInSeconds));
                auto* samples = reinterpret_cast<float*>(chunk.samples.data());
                for (qint32 frame = 0; frame < fadeFrames; ++frame)
                {
                    const float gain = static_cast<float>(frame) / static_cast<float>(fadeFrames);
                    for (qint32 channel = 0; channel < m_impl->outChannels; ++channel)
                    {
                        samples[frame * m_impl->outChannels + channel] *= gain;
                    }
                }
                m_impl->loopRestartPending = false;
            }
            return chunk;
        }

        if (received == AVERROR_EOF)
        {
            // 解码器已冲干：先把重采样器里积压的尾巴交出去，再决定循环还是结束。
            // 不按 producedSinceRestart 设门槛：比滤波延迟还短的片段正是「一个采样都还没产出
            // 但尾巴里有数据」的情形，设门槛会把它当成空音轨丢掉。
            if (std::optional<AudioChunk> tail = m_impl->takeResamplerTail(error); tail.has_value())
            {
                return tail;
            }
            if (!m_impl->loop)
            {
                return std::nullopt;
            }
            if (m_impl->producedSinceRestart == 0)
            {
                // 一遍下来一个采样都没有（空音轨 / 数据损坏）：再循环也只会空转
                detail::setError(error, QStringLiteral("音频流没有可播放的采样"));
                return std::nullopt;
            }
            if (!m_impl->restart(error))
            {
                return std::nullopt;
            }
            continue;
        }
        if (received != AVERROR(EAGAIN))
        {
            detail::setError(
                error, QStringLiteral("音频解码失败：%1").arg(detail::avErrorString(received)));
            return std::nullopt;
        }

        // 2) 解码器要更多输入：读包；已读到尾则送 flush 包
        if (m_impl->inputExhausted)
        {
            if (m_impl->flushSent)
            {
                // 已冲干却仍要输入：理论不会发生，保守按结束处理，避免死循环
                return std::nullopt;
            }
            // flush 包也可能被拒（EAGAIN：解码器里还有输出没取完）：下一轮重送，
            // 不能就此放弃，否则整段音频会静默停掉
            const int flushResult = avcodec_send_packet(m_impl->codec.get(), nullptr);
            if (flushResult == AVERROR(EAGAIN))
            {
                continue;
            }
            if (flushResult < 0)
            {
                detail::setError(error, QStringLiteral("冲干音频解码器失败：%1")
                                            .arg(detail::avErrorString(flushResult)));
                return std::nullopt;
            }
            m_impl->flushSent = true;
            continue;
        }

        if (!m_impl->havePacket)
        {
            if (++scanned > kMaxPacketsPerChunk)
            {
                detail::setError(error, QStringLiteral("音频包数量异常，停止解码"));
                return std::nullopt;
            }
            const int readResult = av_read_frame(m_impl->format.get(), m_impl->packet.get());
            if (readResult == AVERROR_EOF)
            {
                // 置标志后回到循环顶部统一处理 flush（那里会看返回值并允许重送）
                m_impl->inputExhausted = true;
                continue;
            }
            if (readResult < 0)
            {
                detail::setError(
                    error,
                    QStringLiteral("读取音频包失败：%1").arg(detail::avErrorString(readResult)));
                return std::nullopt;
            }
            m_impl->havePacket = true;
        }

        if (m_impl->packet->stream_index != m_impl->streamIndex)
        {
            av_packet_unref(m_impl->packet.get());
            m_impl->havePacket = false;
            continue;
        }

        const int sendResult = avcodec_send_packet(m_impl->codec.get(), m_impl->packet.get());
        av_packet_unref(m_impl->packet.get());
        m_impl->havePacket = false;
        if (sendResult < 0 && sendResult != AVERROR(EAGAIN))
        {
            detail::setError(
                error, QStringLiteral("送入音频包失败：%1").arg(detail::avErrorString(sendResult)));
            return std::nullopt;
        }
    }
}
}  // namespace my_dock::wallpaper::media
