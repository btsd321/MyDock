/**
 * @file   tst_audioloopback.cpp
 * @brief  AudioLoopback 单元测试：启动、回调、重复启停与设备信息。
 *
 * @details
 * loopback 采集需要真实的默认播放设备，而 CI 与无音频设备的机器上可能一个都没有，
 * 因此用例的策略是：
 * - 空回调、重复 stop、混音换算这类不依赖设备的用例无条件执行；
 * - 需要设备的用例在 `start()` 返回 false 时 `QSKIP`（记下 `error` 便于排查）；
 * - **不断言一定有声音**：静音状态下 loopback 也可能一帧都不产生，
 *   只验证「启动成功 → 停止干净、线程不残留」。
 *
 * @warning 回调来自采集线程，用例里只用 `QAtomicInt` 计数，
 *          不碰 QWidget / 任何非线程安全对象。
 */
#include <QAtomicInt>
#include <QList>
#include <QString>
#include <QThread>
#include <array>

#include <QtTest/QtTest>

#include "win/audio/AudioCallbackGuard.hpp"
#include "win/audio/AudioLoopback.hpp"

namespace
{
/**
 * @brief 帧计数器：只统计回调次数与采样点总数，全部是原子操作。
 */
struct FrameCounter
{
    // 显式 {0} 初始化：不依赖 QAtomicInt 默认构造的清零行为，静音设备下也不会读到脏值
    QAtomicInt frames{0};       ///< 收到的帧（回调次数）
    QAtomicInt samples{0};      ///< 收到的采样点总数
    QAtomicInt emptyFrames{0};  ///< 空帧或空指针的异常次数
};
}  // namespace

/**
 * @brief AudioLoopback 测试夹具。
 */
class AudioLoopbackTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 交织多声道到单声道的三种采样格式换算，不依赖音频设备。
     */
    void mixToMono_convertsEverySupportedFormat();

    /**
     * @brief 空回调必须被拒绝，不创建采集线程。
     */
    void start_emptyCallback_returnsFalse();

    /**
     * @brief 有设备时启动成功并能干净停止；无设备时跳过。
     */
    void start_withDefaultDevice_startsAndStops();

    /**
     * @brief 启动成功后设备信息（采样率、声道数）应是有效值。
     */
    void start_deviceInfoIsValid();

    /**
     * @brief 已在运行时再次 start 返回 false 并说明原因，且不影响正在跑的采集。
     */
    void start_whileRunning_isRejected();

    /**
     * @brief stop 可重入，且未启动时调用无副作用。
     */
    void stop_isReentrant();

    /**
     * @brief 回调守卫：禁用后不再接受新回调，且必须等在途回调退出才算 idle。
     */
    void callbackGuard_tracksInFlightCallbacks();

    /**
     * @brief `stop()` 返回时不得还有回调在执行（用回调里的原子在途计数验证）。
     */
    void stop_returnsAfterInFlightCallbackFinished();

    /**
     * @brief `stop()` 之后可以重新 `start()`：worker 与待回收列表都被正确回收。
     */
    void restart_afterStop_startsAgain();
};

void AudioLoopbackTest::mixToMono_convertsEverySupportedFormat()
{
    using my_dock::win::AudioSampleFormat;
    using my_dock::win::mixToMono;

    // float32 立体声：左右取均值
    {
        const std::array<float, 4> interleaved = {0.5F, -0.5F, 0.25F, 0.75F};
        QList<float> mono;
        mixToMono(reinterpret_cast<const quint8*>(interleaved.data()), 2, 2,
                  AudioSampleFormat::Float32, &mono);
        QCOMPARE(mono.size(), qsizetype(2));
        QVERIFY(qFuzzyIsNull(mono[0]));         // (0.5 + -0.5) / 2
        QVERIFY(qFuzzyCompare(mono[1], 0.5F));  // (0.25 + 0.75) / 2
    }

    // int16 单声道：16 位满幅负值应换算成 -1
    {
        const std::array<qint16, 2> interleaved = {16384, -32768};
        QList<float> mono;
        mixToMono(reinterpret_cast<const quint8*>(interleaved.data()), 2, 1,
                  AudioSampleFormat::Int16, &mono);
        QCOMPARE(mono.size(), qsizetype(2));
        QVERIFY(qFuzzyCompare(mono[0], 0.5F));
        QVERIFY(qFuzzyCompare(mono[1], -1.0F));
    }

    // int32 立体声：2^30 / 2^31 = 0.5，两声道相同所以仍是 0.5
    {
        const std::array<qint32, 2> interleaved = {1073741824, 1073741824};
        QList<float> mono;
        mixToMono(reinterpret_cast<const quint8*>(interleaved.data()), 1, 2,
                  AudioSampleFormat::Int32, &mono);
        QCOMPARE(mono.size(), qsizetype(1));
        QVERIFY(qFuzzyCompare(mono[0], 0.5F));
    }

    // 8 声道只取前两声道：第 3 声道及以后塞满 0.9 不应影响结果
    {
        std::array<float, 16> interleaved{};  // 2 帧 × 8 声道
        for (qsizetype index = 0; index < 16; ++index)
        {
            interleaved[static_cast<std::size_t>(index)] = 0.9F;
        }
        interleaved[0] = 0.2F;
        interleaved[1] = 0.4F;
        interleaved[8] = 0.2F;
        interleaved[9] = 0.4F;
        QList<float> mono;
        mixToMono(reinterpret_cast<const quint8*>(interleaved.data()), 2, 8,
                  AudioSampleFormat::Float32, &mono);
        QCOMPARE(mono.size(), qsizetype(2));
        QVERIFY(qFuzzyCompare(mono[0], 0.3F));
        QVERIFY(qFuzzyCompare(mono[1], 0.3F));
    }

    // 声道数为 0 是脏数据：按单声道处理，不能除以 0 也不能越界读
    {
        const std::array<float, 2> interleaved = {0.5F, -0.25F};
        QList<float> mono;
        mixToMono(reinterpret_cast<const quint8*>(interleaved.data()), 2, 0,
                  AudioSampleFormat::Float32, &mono);
        QCOMPARE(mono.size(), qsizetype(2));
        QVERIFY(qFuzzyCompare(mono[0], 0.5F));
        QVERIFY(qFuzzyCompare(mono[1], -0.25F));
    }

    // 空指针 / 0 帧：输出按静音填充，不崩溃；output 为空指针时直接返回
    {
        QList<float> mono;
        mixToMono(nullptr, 3, 2, AudioSampleFormat::Float32, &mono);
        QCOMPARE(mono.size(), qsizetype(3));
        for (const float sample : mono)
        {
            QVERIFY(qFuzzyIsNull(sample));
        }
        mixToMono(nullptr, 0, 0, AudioSampleFormat::Float32, nullptr);
    }
}

void AudioLoopbackTest::start_emptyCallback_returnsFalse()
{
    my_dock::win::AudioLoopback loopback;
    QString error;
    my_dock::win::AudioStartError errorCode = my_dock::win::AudioStartError::None;
    QVERIFY(!loopback.start(my_dock::win::AudioFrameCallback(), &error, &errorCode));
    QVERIFY(!error.isEmpty());
    QCOMPARE(errorCode, my_dock::win::AudioStartError::NoCallback);
    QVERIFY(!loopback.isActive());
}

void AudioLoopbackTest::start_withDefaultDevice_startsAndStops()
{
    my_dock::win::AudioLoopback loopback;
    FrameCounter counter;
    QString error;
    const bool started = loopback.start(
        [&counter](const float* samples, qsizetype count)
        {
            if (samples == nullptr || count <= 0)
            {
                counter.emptyFrames.fetchAndAddRelaxed(1);
                return;
            }
            counter.frames.fetchAndAddRelaxed(1);
            counter.samples.fetchAndAddRelaxed(static_cast<int>(count));
        },
        &error);
    if (!started)
    {
        QSKIP(qPrintable(QStringLiteral("没有可用的音频输出设备或初始化失败：") + error));
    }

    QVERIFY(loopback.isActive());
    // 200 ms 足够采集线程跑几十轮；静音时可能一帧都没有，因此只记录不断言
    QTest::qWait(200);
    qInfo() << "200 ms 内回调" << counter.frames.loadRelaxed() << "次，共"
            << counter.samples.loadRelaxed() << "个采样点，空帧"
            << counter.emptyFrames.loadRelaxed() << "次";

    loopback.stop();
    QVERIFY(!loopback.isActive());
}

void AudioLoopbackTest::start_deviceInfoIsValid()
{
    my_dock::win::AudioLoopback loopback;
    QString error;
    const bool started = loopback.start(
        [](const float* /*samples*/, qsizetype /*count*/)
        {
        },
        &error);
    if (!started)
    {
        QSKIP(qPrintable(QStringLiteral("没有可用的音频输出设备或初始化失败：") + error));
    }

    qInfo() << "设备 id" << loopback.deviceId() << "采样率" << loopback.sampleRate() << "声道数"
            << loopback.channelCount();
    // 共享模式混音采样率一定落在常见区间，声道数至少 1
    QVERIFY(loopback.sampleRate() >= 8000.0);
    QVERIFY(loopback.sampleRate() <= 384000.0);
    QVERIFY(loopback.channelCount() >= 1);

    loopback.stop();
    // 停止后设备信息被清空（采集线程已回收）
    QVERIFY(qFuzzyIsNull(loopback.sampleRate()));
    QCOMPARE(loopback.channelCount(), 0);
}

void AudioLoopbackTest::start_whileRunning_isRejected()
{
    my_dock::win::AudioLoopback loopback;
    QString error;
    const bool started = loopback.start(
        [](const float* /*samples*/, qsizetype /*count*/)
        {
        },
        &error);
    if (!started)
    {
        QSKIP(qPrintable(QStringLiteral("没有可用的音频输出设备或初始化失败：") + error));
    }

    const QString firstDeviceId = loopback.deviceId();
    const qreal firstSampleRate = loopback.sampleRate();
    QVERIFY(loopback.isActive());

    // 第二次 start 必须明确拒绝：静默忽略新回调会让调用方以为换上了新回调。
    // 拒绝后正在跑的采集不受影响（设备 id 与采样率不变）
    QString secondError;
    my_dock::win::AudioStartError secondErrorCode = my_dock::win::AudioStartError::None;
    const bool secondStarted = loopback.start(
        [](const float* /*samples*/, qsizetype /*count*/)
        {
        },
        &secondError, &secondErrorCode);
    QVERIFY(!secondStarted);
    QVERIFY(!secondError.isEmpty());
    // 设备正常时是 AlreadyRunning；设备恰好在重开时是 DeviceReopening。
    // 两者都表示「不要重复 start()」，区别只在提示文案与是否该立即重试
    QVERIFY(secondErrorCode == my_dock::win::AudioStartError::AlreadyRunning ||
            secondErrorCode == my_dock::win::AudioStartError::DeviceReopening);
    QVERIFY(loopback.isActive());
    QCOMPARE(loopback.deviceId(), firstDeviceId);
    QCOMPARE(loopback.sampleRate(), firstSampleRate);

    loopback.stop();
    QVERIFY(!loopback.isActive());
}

void AudioLoopbackTest::stop_isReentrant()
{
    my_dock::win::AudioLoopback loopback;
    // 未启动时 stop 必须是无操作
    loopback.stop();
    QVERIFY(!loopback.isActive());

    QString error;
    const bool started = loopback.start(
        [](const float* /*samples*/, qsizetype /*count*/)
        {
        },
        &error);
    if (!started)
    {
        QSKIP(qPrintable(QStringLiteral("没有可用的音频输出设备或初始化失败：") + error));
    }

    loopback.stop();
    loopback.stop();
    QVERIFY(!loopback.isActive());
}

void AudioLoopbackTest::callbackGuard_tracksInFlightCallbacks()
{
    // 不依赖音频设备：直接驱动守卫，验证 stop() 承诺背后的机制本身
    my_dock::win::AudioCallbackGuard guard;
    QVERIFY(guard.tryBegin());
    // 有在途回调时禁用：新回调被拒，但 waitForIdle 必须等不到 0
    guard.disable();
    QVERIFY(!guard.tryBegin());
    QVERIFY(!guard.waitForIdle(50));
    // 在途回调退出后才算 idle
    guard.end();
    QVERIFY(guard.waitForIdle(50));
}

void AudioLoopbackTest::stop_returnsAfterInFlightCallbackFinished()
{
    my_dock::win::AudioLoopback loopback;
    QAtomicInt inFlight{0};
    QAtomicInt finishedCallbacks{0};

    const bool started = loopback.start(
        [&inFlight, &finishedCallbacks](const float* /*samples*/, qsizetype /*count*/)
        {
            inFlight.fetchAndAddRelaxed(1);
            // 故意让回调多停一会儿：stop() 必须等它退出，而不是直接返回
            QThread::msleep(30);
            inFlight.fetchAndAddRelaxed(-1);
            finishedCallbacks.fetchAndAddRelaxed(1);
        },
        nullptr);
    if (!started)
    {
        QSKIP("没有可用的音频输出设备或初始化失败");
    }

    // 让回调有机会跑起来（静音设备下也可能一帧都没有，那就退化成 trivially 成立）
    QTest::qWait(120);
    loopback.stop();

    // stop() 返回后不得还有回调在执行；有回调跑过的话也必须都已经收尾
    QCOMPARE(inFlight.loadRelaxed(), 0);
    QVERIFY(finishedCallbacks.loadRelaxed() >= 0);
}

void AudioLoopbackTest::restart_afterStop_startsAgain()
{
    my_dock::win::AudioLoopback loopback;
    QString error;
    const bool firstStarted = loopback.start(
        [](const float* /*samples*/, qsizetype /*count*/)
        {
        },
        &error);
    if (!firstStarted)
    {
        QSKIP(qPrintable(QStringLiteral("没有可用的音频输出设备或初始化失败：") + error));
    }
    loopback.stop();
    QVERIFY(!loopback.isActive());

    // stop → start 是唯一的重启路径：worker 与待回收列表没清干净时这里会失败
    my_dock::win::AudioStartError errorCode = my_dock::win::AudioStartError::None;
    const bool secondStarted = loopback.start(
        [](const float* /*samples*/, qsizetype /*count*/)
        {
        },
        &error, &errorCode);
    QVERIFY2(secondStarted, qPrintable(error));
    QCOMPARE(errorCode, my_dock::win::AudioStartError::None);
    QVERIFY(loopback.isActive());
    QVERIFY(loopback.channelCount() >= 1);

    loopback.stop();
    QVERIFY(!loopback.isActive());
}

QTEST_GUILESS_MAIN(AudioLoopbackTest)

#include "tst_audioloopback.moc"
