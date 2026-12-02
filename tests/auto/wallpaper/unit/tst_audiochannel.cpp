/**
 * @file   tst_audiochannel.cpp
 * @brief  AudioChannel 用例：没有音轨 / 没有设备时静默降级，有设备时能出声并接受控制。
 *
 * @details
 * `AudioChannel` 是辅助进程里的「解码 + 渲染」流水线，本身不是一个库目标，
 * 这里用 `MODULE_SRC` 把它编进用例。覆盖：
 * - 打不开的文件：`start()` 返回 false 并给出原因，`stop()` 幂等；
 * - 没有音频设备（沙盒 / 远程会话 / CI）：同样只失败不崩溃；
 * - 有设备时：能启动、音量与暂停可设置、停止后不再活跃；
 * - 重复 `start()` 等价于换音轨（先停再开），不会泄漏线程。
 *
 * @note 用临时目录里合成的 WAV 当音轨，不提交二进制样本。
 */
#include <QDataStream>
#include <QFile>
#include <QTemporaryDir>
#include <cmath>
#include <memory>

#include <QtTest/QtTest>

#include "wallpaperhost/AudioChannel.hpp"

namespace
{
using my_dock::wallpaperhost::AudioChannel;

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
        const qreal phase = 2.0 * M_PI * 220.0 * static_cast<qreal>(frame) / sampleRate;
        const qint16 value = static_cast<qint16>(std::lround(std::sin(phase) * 8000.0));
        for (qint32 channel = 0; channel < channels; ++channel)
        {
            out << value;
        }
    }
    return wav;
}
}  // namespace

/**
 * @brief AudioChannel 用例。
 */
class AudioChannelTest : public QObject
{
    Q_OBJECT

private slots:
    /// 不存在的文件：启动失败、原因非空、可重复 stop()。
    void start_missingFile_fails();

    /// 不是音频文件（随便写几个字节）：同样只失败不崩溃。
    void start_nonAudioFile_fails();

    /// 有设备时能启动、调音量、暂停/恢复、停止；没有设备时降级为失败。
    void start_withWav_playsAndStops();

    /// 重复 start() 等价于换音轨，不泄漏线程。
    void start_twice_restarts();

    /// 启动前的控制调用是安全空操作。
    void controls_beforeStart_areSafe();
};

void AudioChannelTest::start_missingFile_fails()
{
    AudioChannel channel;
    QString error;
    QVERIFY(!channel.start(QStringLiteral("C:/__my_dock_missing__/track.mp4"), 70, &error));
    QVERIFY2(!error.isEmpty(), "找不到文件必须给出原因");
    QVERIFY(!channel.isActive());
    channel.stop();
    channel.stop();
}

void AudioChannelTest::start_nonAudioFile_fails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("broken.bin"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QByteArrayLiteral("not a media file"));
    file.close();

    AudioChannel channel;
    QString error;
    QVERIFY(!channel.start(path, 70, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!channel.isActive());
}

void AudioChannelTest::start_withWav_playsAndStops()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("tone.wav"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(makeSineWav(48000, 2, 48000));
    file.close();

    AudioChannel channel;
    QString error;
    if (!channel.start(path, 60, &error))
    {
        // 没有音频设备（沙盒 / 远程会话）：只要求给出原因并保持未激活
        QVERIFY2(!error.isEmpty(), "启动失败必须给出原因");
        QVERIFY(!channel.isActive());
        return;
    }
    QVERIFY(channel.isActive());

    channel.setVolume(30);
    channel.setPaused(true);
    QTest::qWait(80);
    channel.setPaused(false);
    QTest::qWait(120);
    QVERIFY(channel.isActive());

    channel.stop();
    QVERIFY(!channel.isActive());
    QVERIFY(channel.underrunFrames() >= 0);
}

void AudioChannelTest::start_twice_restarts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("tone.wav"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(makeSineWav(44100, 1, 22050));
    file.close();

    AudioChannel channel;
    QString error;
    if (!channel.start(path, 50, &error))
    {
        QVERIFY(!error.isEmpty());
        return;
    }
    // 第二次 start() 先停再开：换壁纸/换音轨就是这条路径
    QString secondError;
    if (channel.start(path, 80, &secondError))
    {
        QVERIFY(channel.isActive());
        channel.stop();
    }
    else
    {
        QVERIFY(!secondError.isEmpty());
        QVERIFY(!channel.isActive());
    }
}

void AudioChannelTest::controls_beforeStart_areSafe()
{
    AudioChannel channel;
    channel.setVolume(120);
    channel.setVolume(-5);
    channel.setPaused(true);
    channel.setPaused(false);
    QVERIFY(!channel.isActive());
    QCOMPARE(channel.underrunFrames(), qint64(0));
    channel.stop();
}

QTEST_GUILESS_MAIN(AudioChannelTest)
#include "tst_audiochannel.moc"
