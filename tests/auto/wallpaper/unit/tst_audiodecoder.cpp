/**
 * @file   tst_audiodecoder.cpp
 * @brief  AudioDecoder 用例：合成 WAV 后解码，验证输出格式、帧数、循环与回绕。
 *
 * @details
 * 不提交二进制样本：用例在临时目录里就地写一个最小 WAV（RIFF + PCM16），
 * 让 FFmpeg 从文件路径读（与生产一致，不走 qrc）。覆盖四件事：
 * - 输出固定为 float32 交织，字节数与「帧数 × 声道 × 4」一致；
 * - 需要重采样时帧数按采样率比例变化；
 * - `loop = false` 时到结尾返回 `nullopt`，`loop = true` 时回到开头并置 `loopRestarted`；
 * - `rewind()` 把位置拉回 0。
 *
 * @note 只依赖 QtCore 与模块库，可在无 GUI 环境跑；没有音频设备也能通过。
 */
#include <QDataStream>
#include <QFile>
#include <QTemporaryDir>
#include <cmath>
#include <memory>

#include <QtTest/QtTest>

#include "wallpaper/media/AudioDecoder.hpp"

namespace
{
using my_dock::wallpaper::media::AudioChunk;
using my_dock::wallpaper::media::AudioDecoder;

/**
 * @brief 生成一段 PCM16 正弦 WAV。
 * @param sampleRate 采样率。
 * @param channels 声道数。
 * @param frames 帧数。
 * @return WAV 字节。
 */
QByteArray makeSineWav(qint32 sampleRate, qint32 channels, qint32 frames)
{
    constexpr qint32 kBytesPerSample = 2;
    const qint32 dataBytes = frames * channels * kBytesPerSample;
    QByteArray wav;
    QDataStream out(&wav, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << static_cast<quint32>(36 + dataBytes);
    out.writeRawData("WAVE", 4);
    out.writeRawData("fmt ", 4);
    out << static_cast<quint32>(16) << static_cast<quint16>(1) << static_cast<quint16>(channels)
        << static_cast<quint32>(sampleRate)
        << static_cast<quint32>(sampleRate * channels * kBytesPerSample)
        << static_cast<quint16>(channels * kBytesPerSample) << static_cast<quint16>(16);
    out.writeRawData("data", 4);
    out << static_cast<quint32>(dataBytes);
    for (qint32 frame = 0; frame < frames; ++frame)
    {
        const qreal phase = 2.0 * M_PI * 440.0 * static_cast<qreal>(frame) / sampleRate;
        const qint16 value = static_cast<qint16>(std::lround(std::sin(phase) * 12000.0));
        for (qint32 channel = 0; channel < channels; ++channel)
        {
            out << value;
        }
    }
    return wav;
}

/**
 * @brief 把 WAV 写到临时文件。
 * @param dir 临时目录。
 * @param name 文件名。
 * @param bytes WAV 字节。
 * @return 绝对路径；写失败返回空串。
 */
QString writeWav(const QTemporaryDir& dir, const QString& name, const QByteArray& bytes)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return {};
    }
    file.write(bytes);
    file.close();
    return path;
}

/**
 * @brief 把一个解码器的输出全部读完。
 * @param decoder 目标解码器。
 * @param maxChunks 最多读多少段（防死循环）。
 * @return 依次返回的段；出错时提前结束。
 */
QList<AudioChunk> drain(AudioDecoder& decoder, qint32 maxChunks)
{
    QList<AudioChunk> chunks;
    for (qint32 index = 0; index < maxChunks; ++index)
    {
        QString error;
        const std::optional<AudioChunk> chunk = decoder.nextChunk(&error);
        if (!chunk.has_value())
        {
            break;
        }
        chunks.append(*chunk);
    }
    return chunks;
}
}  // namespace

/**
 * @brief AudioDecoder 用例。
 */
class AudioDecoderTest : public QObject
{
    Q_OBJECT

private slots:
    /// 打开不存在的文件失败，错误信息非空。
    void openMissingFile_fails();

    /// 没有音轨的文件按失败处理（不是崩溃），调用方据此把 hasAudio 记为 false。
    void openWithoutAudioTrack_fails();

    /// 48k 立体声原样解码：每段都是 float32 交织，字节数与帧数一致。
    void decodeMatchingFormat_producesFloatChunks();

    /// 44.1k 单声道重采样到 48k 立体声：帧数按采样率比例变化、声道数变成 2。
    void resample44kMonoTo48kStereo_scalesFrames();

    /// loop = false 时读到结尾返回 nullopt。
    void decodeWithoutLoop_endsAtEof();

    /// loop = true 时回到开头，并给出 loopRestarted 标记与归零的位置。
    void decodeWithLoop_restartsFromZero();

    /// rewind() 把段位置拉回 0。
    void rewind_resetsPosition();
};

void AudioDecoderTest::openMissingFile_fails()
{
    AudioDecoder decoder;
    AudioDecoder::Options options;
    QString error;
    QVERIFY(!decoder.open(QStringLiteral("C:/__my_dock_missing__/audio.wav"), options, &error));
    QVERIFY2(!error.isEmpty(), "打不开文件时必须给出原因");
    QVERIFY(!decoder.isOpen());
}

void AudioDecoderTest::openWithoutAudioTrack_fails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // 一个只有视频轨的「文件」太麻烦：用空 WAV 头（没有 data）代替，同样没有可解码的音频帧
    const QString path = writeWav(dir, QStringLiteral("empty.wav"), makeSineWav(48000, 2, 0));
    QVERIFY(!path.isEmpty());
    AudioDecoder decoder;
    AudioDecoder::Options options;
    options.loop = true;  // 空音轨即使要求循环也必须立刻结束，不能空转
    QString error;
    const bool opened = decoder.open(path, options, &error);
    if (opened)
    {
        QString chunkError;
        const std::optional<AudioChunk> chunk = decoder.nextChunk(&chunkError);
        QVERIFY(!chunk.has_value());
        QVERIFY2(!chunkError.isEmpty(), "空音轨必须给出原因");
    }
    else
    {
        QVERIFY(!error.isEmpty());
    }
}

void AudioDecoderTest::decodeMatchingFormat_producesFloatChunks()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    constexpr qint32 kSampleRate = 48000;
    constexpr qint32 kChannels = 2;
    constexpr qint32 kFrames = kSampleRate / 10;  // 100ms
    const QString path = writeWav(dir, QStringLiteral("stereo.wav"),
                                  makeSineWav(kSampleRate, kChannels, kFrames));
    QVERIFY(!path.isEmpty());

    AudioDecoder decoder;
    AudioDecoder::Options options;
    options.sampleRate = kSampleRate;
    options.channels = kChannels;
    options.loop = false;
    QString error;
    QVERIFY2(decoder.open(path, options, &error), qPrintable(error));
    QVERIFY(decoder.isOpen());
    QVERIFY(decoder.durationMs() > 0);

    const QList<AudioChunk> chunks = drain(decoder, 100);
    QVERIFY(!chunks.isEmpty());
    qint32 totalFrames = 0;
    for (const AudioChunk& chunk : chunks)
    {
        QVERIFY(chunk.frames > 0);
        QCOMPARE(chunk.samples.size(), static_cast<qsizetype>(chunk.frames) * kChannels * 4);
        totalFrames += chunk.frames;
    }
    // PCM16 100ms 正好 4800 帧；解码器可能把最后一帧补齐/截断，允许 ±1% 的误差
    QVERIFY2(qAbs(totalFrames - kFrames) <= kFrames / 100,
             qPrintable(QStringLiteral("total=%1 expected=%2").arg(totalFrames).arg(kFrames)));
    // 第一段带淡入标记（起播也按「循环点」处理）
    QVERIFY(chunks.first().loopRestarted);
}

void AudioDecoderTest::resample44kMonoTo48kStereo_scalesFrames()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    constexpr qint32 kSourceRate = 44100;
    constexpr qint32 kSourceFrames = 4410;  // 100ms
    const QString path = writeWav(dir, QStringLiteral("mono44k.wav"),
                                  makeSineWav(kSourceRate, 1, kSourceFrames));
    QVERIFY(!path.isEmpty());

    AudioDecoder decoder;
    AudioDecoder::Options options;
    options.sampleRate = 48000;
    options.channels = 2;
    options.loop = false;
    QString error;
    QVERIFY2(decoder.open(path, options, &error), qPrintable(error));

    const QList<AudioChunk> chunks = drain(decoder, 200);
    QVERIFY(!chunks.isEmpty());
    qint32 totalFrames = 0;
    for (const AudioChunk& chunk : chunks)
    {
        QCOMPARE(chunk.samples.size(), static_cast<qsizetype>(chunk.frames) * 2 * 4);
        totalFrames += chunk.frames;
    }
    const qint32 expected = kSourceFrames * 48000 / 44100;  // 4800
    QVERIFY2(qAbs(totalFrames - expected) <= expected / 50,
             qPrintable(QStringLiteral("total=%1 expected=%2").arg(totalFrames).arg(expected)));
}

void AudioDecoderTest::decodeWithoutLoop_endsAtEof()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeWav(dir, QStringLiteral("short.wav"), makeSineWav(48000, 2, 480));
    AudioDecoder decoder;
    AudioDecoder::Options options;
    options.loop = false;
    QString error;
    QVERIFY2(decoder.open(path, options, &error), qPrintable(error));

    // 一直读到 nullopt：不能死循环，也不能报错
    qint32 iterations = 0;
    while (true)
    {
        QString chunkError;
        const std::optional<AudioChunk> chunk = decoder.nextChunk(&chunkError);
        if (!chunk.has_value())
        {
            QVERIFY2(chunkError.isEmpty(), qPrintable(chunkError));
            break;
        }
        QVERIFY(++iterations < 1000);
    }
    QVERIFY(iterations > 0);
}

void AudioDecoderTest::decodeWithLoop_restartsFromZero()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeWav(dir, QStringLiteral("loop.wav"), makeSineWav(48000, 2, 960));
    AudioDecoder decoder;
    AudioDecoder::Options options;
    options.loop = true;
    QString error;
    QVERIFY2(decoder.open(path, options, &error), qPrintable(error));

    const QList<AudioChunk> chunks = drain(decoder, 200);
    QVERIFY(chunks.size() > 2);
    // 第一段是起播淡入，之后必然出现一次「回到开头」
    bool sawRestart = false;
    for (qsizetype index = 1; index < chunks.size(); ++index)
    {
        if (chunks.at(index).loopRestarted)
        {
            sawRestart = true;
            QCOMPARE(chunks.at(index).positionMs, qint64(0));
            break;
        }
    }
    QVERIFY2(sawRestart, "循环解码必须在回到开头时给出 loopRestarted");
}

void AudioDecoderTest::rewind_resetsPosition()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeWav(dir, QStringLiteral("rewind.wav"), makeSineWav(48000, 2, 4800));
    AudioDecoder decoder;
    AudioDecoder::Options options;
    options.loop = false;
    QString error;
    QVERIFY2(decoder.open(path, options, &error), qPrintable(error));

    // PCM WAV 整个文件通常只出一帧，读一段就把位置推到结尾附近
    const std::optional<AudioChunk> first = decoder.nextChunk(&error);
    QVERIFY2(first.has_value(), qPrintable(error));
    decoder.rewind();
    const std::optional<AudioChunk> afterRewind = decoder.nextChunk(&error);
    QVERIFY2(afterRewind.has_value(), qPrintable(error));
    QCOMPARE(afterRewind->positionMs, qint64(0));
    QVERIFY(afterRewind->loopRestarted);
}

QTEST_GUILESS_MAIN(AudioDecoderTest)
#include "tst_audiodecoder.moc"
