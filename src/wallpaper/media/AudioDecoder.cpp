/**
 * @file   AudioDecoder.cpp
 * @brief  循环音频解码实现（判据与生命周期见头文件）。
 *
 * @details
 * 解码循环是一个「按需推进」的状态机：`nextChunk()` 反复
 * `avcodec_receive_frame()`，拿不到帧就 `av_read_frame()` 喂包；读到文件尾先
 * `avcodec_send_packet(nullptr)` 冲干解码器，冲干后按 `Options::loop` 决定 seek 回 0 还是结束。
 * 这样就不需要把「部分帧」留到下一次调用，链路简单、不会有跨帧越界。
 *
 * 循环点：回到开头时给第一段加 3ms 淡入，避免接缝处的爆音；尾部的淡出没有做（要提前一段
 * 才能知道哪段是最后一段），作为后续可选项记在计划里。
 */
#include <QLoggingCategory>
#include <algorithm>
#include <cmath>
#include <cstring>

#include "wallpaper/media/AudioDecoder.hpp"
#include "wallpaper/media/FfmpegHandles.hpp"
#include "wallpaper/media/FfmpegUtils.hpp"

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

    detail::FormatContextPtr format;  ///< 封装上下文
    detail::CodecContextPtr codec;    ///< 解码器上下文
    detail::FramePtr frame;           ///< 解码出的帧
    detail::PacketPtr packet;         ///< 读到的包
    detail::SwrContextPtr resampler;  ///< 重采样上下文（→ float32 交织）
    qint32 streamIndex{-1};           ///< 音轨下标
    qint32 outRate{0};                ///< 输出采样率
    qint32 outChannels{0};            ///< 输出声道数
    bool loop{true};                  ///< 到结尾是否回到开头
    bool havePacket{false};           ///< packet 里是否有一个待送的包
    bool inputExhausted{false};       ///< 是否已读到文件尾并送过 flush 包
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
        detail::setError(error, QStringLiteral("音频回到开头失败：%1")
                                     .arg(detail::avErrorString(seekResult)));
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
    positionSamples = 0;
    producedSinceRestart = 0;
    loopRestartPending = true;
    return true;
}

AudioDecoder::AudioDecoder() : m_impl(std::make_unique<Impl>())
{
}

AudioDecoder::~AudioDecoder() = default;

AudioDecoder::AudioDecoder(AudioDecoder&&) noexcept = default;

AudioDecoder& AudioDecoder::operator=(AudioDecoder&&) noexcept = default;

bool AudioDecoder::open(const QString& path, const Options& options, QString* error)
{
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

    AVFormatContext* rawFormat = nullptr;
    int result = avformat_open_input(&rawFormat, path.toUtf8().constData(), nullptr, nullptr);
    if (result < 0 || rawFormat == nullptr)
    {
        detail::setError(error, QStringLiteral("打开音频文件失败：%1")
                                     .arg(detail::avErrorString(result)));
        return false;
    }
    m_impl->format.reset(rawFormat);

    result = avformat_find_stream_info(rawFormat, nullptr);
    if (result < 0)
    {
        detail::setError(error, QStringLiteral("读取音频流信息失败：%1")
                                     .arg(detail::avErrorString(result)));
        close();
        return false;
    }

    m_impl->streamIndex =
        av_find_best_stream(rawFormat, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (m_impl->streamIndex < 0)
    {
        // 很多壁纸本身没有音轨：这是正常情况，不是错误（调用方按 hasAudio=false 处理）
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
        detail::setError(error, QStringLiteral("复制音频解码参数失败：%1")
                                     .arg(detail::avErrorString(result)));
        close();
        return false;
    }
    result = avcodec_open2(m_impl->codec.get(), decoder, nullptr);
    if (result < 0)
    {
        detail::setError(error, QStringLiteral("打开音频解码器失败：%1")
                                     .arg(detail::avErrorString(result)));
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
    av_channel_layout_uninit(&inputLayout);
    av_channel_layout_uninit(&outputLayout);
    if (result < 0 || rawResampler == nullptr)
    {
        detail::setError(error, QStringLiteral("创建音频重采样器失败：%1")
                                     .arg(detail::avErrorString(result)));
        close();
        return false;
    }
    m_impl->resampler.reset(rawResampler);
    result = swr_init(m_impl->resampler.get());
    if (result < 0)
    {
        detail::setError(error, QStringLiteral("初始化音频重采样器失败：%1")
                                     .arg(detail::avErrorString(result)));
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
    m_impl->havePacket = false;
    m_impl->inputExhausted = false;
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

void AudioDecoder::close()
{
    m_impl->resampler.reset();
    m_impl->frame.reset();
    m_impl->packet.reset();
    m_impl->codec.reset();
    m_impl->format.reset();
    m_impl->streamIndex = -1;
    m_impl->havePacket = false;
    m_impl->inputExhausted = false;
    m_impl->loopRestartPending = false;
    m_impl->durationMs = 0;
    m_impl->positionSamples = 0;
    m_impl->output.clear();
}

bool AudioDecoder::isOpen() const
{
    return m_impl->format != nullptr && m_impl->codec != nullptr && m_impl->resampler != nullptr;
}

qint64 AudioDecoder::durationMs() const
{
    return m_impl->durationMs;
}

void AudioDecoder::rewind()
{
    QString ignored;
    m_impl->restart(&ignored);
}

std::optional<AudioChunk> AudioDecoder::nextChunk(QString* error)
{
    if (!isOpen())
    {
        detail::setError(error, QStringLiteral("音频解码器未打开"));
        return std::nullopt;
    }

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
                detail::setError(error, QStringLiteral("音频重采样失败：%1")
                                             .arg(detail::avErrorString(produced)));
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
            // 解码器已冲干：按设置回到开头或结束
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
            detail::setError(error, QStringLiteral("音频解码失败：%1")
                                         .arg(detail::avErrorString(received)));
            return std::nullopt;
        }

        // 2) 解码器要更多输入：读包（已读到尾就送 flush）
        if (m_impl->inputExhausted)
        {
            // 送过 flush 却仍是 EAGAIN：理论上不会发生，保守按结束处理，避免死循环
            if (!m_impl->loop || m_impl->producedSinceRestart == 0)
            {
                return std::nullopt;
            }
            if (!m_impl->restart(error))
            {
                return std::nullopt;
            }
            continue;
        }

        if (!m_impl->havePacket)
        {
            const int readResult = av_read_frame(m_impl->format.get(), m_impl->packet.get());
            if (readResult == AVERROR_EOF)
            {
                m_impl->inputExhausted = true;
                avcodec_send_packet(m_impl->codec.get(), nullptr);
                continue;
            }
            if (readResult < 0)
            {
                detail::setError(error, QStringLiteral("读取音频包失败：%1")
                                             .arg(detail::avErrorString(readResult)));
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

        const int sendResult =
            avcodec_send_packet(m_impl->codec.get(), m_impl->packet.get());
        av_packet_unref(m_impl->packet.get());
        m_impl->havePacket = false;
        if (sendResult < 0 && sendResult != AVERROR(EAGAIN))
        {
            detail::setError(error, QStringLiteral("送入音频包失败：%1")
                                         .arg(detail::avErrorString(sendResult)));
            return std::nullopt;
        }
    }
}
}  // namespace my_dock::wallpaper::media
