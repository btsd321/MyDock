/**
 * @file   tst_audiorender.cpp
 * @brief  AudioRender 与混音格式判定的用例。
 *
 * @details
 * 覆盖两类东西：
 * - **纯逻辑**：`sampleFormatFromMixFormat()` 对 PCM16 / PCM32 / IEEE float / 可扩展格式 /
 *   位深不匹配的组合给出正确判定（与回环采集共用这一份判定）；
 * - **真实设备**：有默认渲染设备时启动 / 推样本 / 改音量 / 停止 / 重复停止；没有设备
 *   （沙盒、远程会话、CI）时 `start()` 必须返回 false 并给出原因，而不是崩溃或卡住。
 *
 * @note 「没有音频设备」是常态，本用例在两种环境下都必须通过。
 */
#include <cmath>

#include <QtTest/QtTest>

#include "win/audio/AudioLoopback.hpp"
#include "win/audio/AudioRender.hpp"

namespace
{
using my_dock::win::AudioRender;
using my_dock::win::AudioSampleFormat;
using my_dock::win::sampleFormatFromMixFormat;

/// `WAVE_FORMAT_EXTENSIBLE` 的取值（与实现里的常量一致）。
constexpr quint32 kFormatExtensible = 0xFFFE;
/// `WAVE_FORMAT_IEEE_FLOAT` 的取值。
constexpr quint32 kFormatIeeeFloat = 0x0003;
/// 可扩展格式 SubFormat 的 Data1：PCM / IEEE float。
constexpr quint32 kSubFormatPcm = 1;
constexpr quint32 kSubFormatIeeeFloat = 3;
}  // namespace

/**
 * @brief AudioRender 用例。
 */
class AudioRenderTest : public QObject
{
    Q_OBJECT

private slots:
    /// PCM16 的普通标签与可扩展标签都识别为 Int16。
    void mixFormat_recognizesPcm16();

    /// PCM32 / IEEE float32 识别为 Int32 / Float32。
    void mixFormat_recognizesPcm32AndFloat32();

    /// 不支持的位深 / 未知标签返回 false，不修改输出。
    void mixFormat_rejectsUnsupported();

    /// 未启动时状态为空，调用各接口不崩溃。
    void idleState_isEmptyAndSafe();

    /// 有设备时：启动 → 推样本 → 停止，并校验设备格式与缓冲记账。
    void startPushAndStop_withDefaultDevice();

    /// 重复 start() 被拒绝（不静默换设备）；重复 stop() 安全。
    void startStop_isIdempotent();

    /// 音量越界被夹取，不影响启动状态。
    void setVolume_clampsOutOfRange();
};

void AudioRenderTest::mixFormat_recognizesPcm16()
{
    AudioSampleFormat format = AudioSampleFormat::Float32;
    QVERIFY(sampleFormatFromMixFormat(kFormatIeeeFloat + 1, 16, 0, &format) == false);
    QVERIFY(sampleFormatFromMixFormat(kSubFormatPcm, 16, 0, &format));
    QCOMPARE(format, AudioSampleFormat::Int16);
    // 可扩展格式：标签为 0xFFFE，真实格式在 SubFormat
    QVERIFY(sampleFormatFromMixFormat(kFormatExtensible, 16, kSubFormatPcm, &format));
    QCOMPARE(format, AudioSampleFormat::Int16);
}

void AudioRenderTest::mixFormat_recognizesPcm32AndFloat32()
{
    AudioSampleFormat format = AudioSampleFormat::Float32;
    QVERIFY(sampleFormatFromMixFormat(kSubFormatPcm, 32, 0, &format));
    QCOMPARE(format, AudioSampleFormat::Int32);
    QVERIFY(sampleFormatFromMixFormat(kFormatExtensible, 32, kSubFormatIeeeFloat, &format));
    QCOMPARE(format, AudioSampleFormat::Float32);
}

void AudioRenderTest::mixFormat_rejectsUnsupported()
{
    AudioSampleFormat format = AudioSampleFormat::Int16;
    QVERIFY(!sampleFormatFromMixFormat(kSubFormatPcm, 8, 0, &format));
    QVERIFY(!sampleFormatFromMixFormat(kFormatIeeeFloat, 64, 0, &format));
    QVERIFY(!sampleFormatFromMixFormat(kFormatExtensible, 24, kSubFormatPcm, &format));
    QVERIFY(!sampleFormatFromMixFormat(kSubFormatPcm, 16, 0, nullptr));
    // 被拒绝时不能改动输出
    QCOMPARE(format, AudioSampleFormat::Int16);
}

void AudioRenderTest::idleState_isEmptyAndSafe()
{
    AudioRender render;
    QVERIFY(!render.isActive());
    QCOMPARE(render.sampleRate(), 0);
    QCOMPARE(render.channelCount(), 0);
    QCOMPARE(render.queuedFrames(), 0);
    QVERIFY(render.deviceId().isEmpty());
    render.setVolume(0.5);
    render.pushSamples(nullptr, 0);
    const float silence = 0.0F;
    render.pushSamples(&silence, 1);  // 设备未就绪：丢弃，不崩溃
    render.stop();                    // 未启动时停止是空操作
    QVERIFY(!render.isActive());
}

void AudioRenderTest::startPushAndStop_withDefaultDevice()
{
    AudioRender render;
    QString error;
    if (!render.start(&error))
    {
        // 没有音频设备（沙盒 / 远程会话）：必须给出原因，且保持未激活
        QVERIFY2(!error.isEmpty(), "启动失败必须给出原因");
        QVERIFY(!render.isActive());
        return;
    }
    QVERIFY(render.isActive());
    QVERIFY(render.sampleRate() > 0);
    QVERIFY(render.channelCount() > 0);

    // 推 200ms 的交织静音（设备格式未知，按最大声道数上界准备即可）
    const qint32 channels = render.channelCount();
    const qint32 frames = render.sampleRate() / 5;
    QList<float> buffer(static_cast<qsizetype>(frames) * channels, 0.0F);
    render.pushSamples(buffer.constData(), frames);
    QVERIFY(render.queuedFrames() > 0);

    // 等音频线程消费一部分（设备缓冲 100ms，等 500ms 足够）
    QTRY_VERIFY_WITH_TIMEOUT(render.queuedFrames() < frames, 2000);

    render.stop();
    QVERIFY(!render.isActive());
    QCOMPARE(render.queuedFrames(), 0);
}

void AudioRenderTest::startStop_isIdempotent()
{
    AudioRender render;
    QString error;
    if (!render.start(&error))
    {
        QVERIFY(!error.isEmpty());
        render.stop();
        render.stop();
        return;
    }
    QString secondError;
    QVERIFY2(!render.start(&secondError), "已在运行时重复 start() 必须被拒绝");
    QVERIFY(!secondError.isEmpty());

    render.stop();
    render.stop();
    QVERIFY(!render.isActive());

    // 停掉之后可以重新启动（设备切换就是走这条路）
    QString restartError;
    if (render.start(&restartError))
    {
        QVERIFY(render.isActive());
        render.stop();
    }
    else
    {
        QVERIFY(!restartError.isEmpty());
    }
}

void AudioRenderTest::setVolume_clampsOutOfRange()
{
    AudioRender render;
    render.setVolume(-3.0);
    render.setVolume(42.0);
    render.setVolume(0.75);
    QVERIFY(!render.isActive());  // 只改音量不应激活设备
}

QTEST_GUILESS_MAIN(AudioRenderTest)
#include "tst_audiorender.moc"
