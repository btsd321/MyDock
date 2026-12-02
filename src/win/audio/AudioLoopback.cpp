/**
 * @file   AudioLoopback.cpp
 * @brief  AudioLoopback 的公开接口实现：启动/停止状态机、线程回收与多声道混音换算。
 *
 * @details
 * 本文件只放公开 API 与纯数学（`mixToMono`），不包含任何 Win32 / COM 代码：
 * 采集线程、WASAPI 客户端与设备通知都在 [AudioLoopbackWorker.cpp](AudioLoopbackWorker.cpp) 里。
 *
 * `start()` / `stop()` 的语义：
 * - `start()` 拉起采集线程并等它报告初始化结果（最多 2 秒，正常几毫秒），
 *   失败时把线程回收干净并返回 false，不会留下半启动状态；
 *   已被采集在运行 / 设备正在重开 / 上一次线程仍未退出，这三种拒绝原因通过
 *   `AudioStartError` 区分，调用方据此决定要不要重试；
 * - `stop()` 先通过 `requestStop()` 关掉回调使能，等回调退出，再等线程结束；
 *   线程没在超时内退出时把它的 `shared_ptr` 挂到进程级的「待回收」列表，
 *   下一次 `start()` / `stop()` / 析构会回收其中已经结束的项——
 *   因此既不会析构运行中的 `QThread`，也不会永久泄漏。
 *
 * @note `mixToMono` 是公开函数而不是匿名命名空间里的细节：它是本项目里最容易出错的
 *       换算（交织、位深、声道数），必须能在没有音频设备的机器上直接单测。
 */
#include <QDeadlineTimer>
#include <QList>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QString>
#include <memory>
#include <utility>

#include "win/audio/AudioLoopback.hpp"
#include "win/audio/AudioLoopbackWorker.hpp"

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcAudio, "mydock.win.audio")

namespace
{
/// stop() 等待采集线程退出的上限（毫秒）：轮询间隔只有 5 ms，正常一帧内就能退出。
constexpr qint32 kStopTimeoutMs = 3000;
/// stop() 等待在途回调退出的上限（毫秒）：回调本身应当是短操作，1 秒足够。
constexpr qint32 kCallbackIdleTimeoutMs = 1000;
/// `WAVE_FORMAT_EXTENSIBLE` 的取值；本文件刻意不 include 任何 Windows 头，按规范写常量。
constexpr quint32 kWaveFormatExtensible = 0xFFFE;
/// 可扩展格式 `SubFormat` 的 Data1：线性 PCM 与 IEEE float。
constexpr quint32 kSubFormatPcm = 1;
constexpr quint32 kSubFormatIeeeFloat = 3;

/**
 * @brief 待回收的采集线程列表（进程级）。
 * @return 列表引用。
 * @note 所有访问都必须持有 pendingReclaimMutex()：start()/stop() 可能来自不同线程。
 */
QList<std::shared_ptr<AudioLoopbackWorker>>& pendingReclaimWorkers()
{
    static QList<std::shared_ptr<AudioLoopbackWorker>> workers;
    return workers;
}

/**
 * @brief 待回收列表的互斥量。
 * @return 互斥量引用。
 */
QMutex& pendingReclaimMutex()
{
    static QMutex mutex;
    return mutex;
}

/**
 * @brief 回收所有已经自己结束的待回收线程。
 * @return 仍然存活、需要继续挂起的线程数量。
 * @note 从列表移除即释放最后一个引用；此时线程已经 `isFinished()`，
 *       析构一个已结束的 `QThread` 是安全的。
 */
qint32 reclaimFinishedWorkers()
{
    QMutexLocker locker(&pendingReclaimMutex());
    QList<std::shared_ptr<AudioLoopbackWorker>>& workers = pendingReclaimWorkers();
    qint32 stillRunning = 0;
    for (auto it = workers.begin(); it != workers.end();)
    {
        if ((*it) != nullptr && (*it)->isFinished())
        {
            it = workers.erase(it);
        }
        else
        {
            ++stillRunning;
            ++it;
        }
    }
    return stillRunning;
}

/**
 * @brief 把 join 超时的线程挂到待回收列表。
 * @param worker 目标线程，非空。
 * @note 挂起而不是丢弃：线程还有自己的 WASAPI 会话、缓冲与回调捕获对象要释放，
 *       等它自己结束后由下一次进入的回收动作删除。
 */
void parkWorkerForReclaim(const std::shared_ptr<AudioLoopbackWorker>& worker)
{
    QMutexLocker locker(&pendingReclaimMutex());
    pendingReclaimWorkers().append(worker);
}
}  // namespace

AudioLoopback::AudioLoopback() = default;

AudioLoopback::~AudioLoopback()
{
    stop();

    // 退出时再试一次回收：仍然存活的线程只能随进程结束（回调使能已关，不会再回调上层）
    const qint32 stillRunning = reclaimFinishedWorkers();
    if (stillRunning > 0)
    {
        qCWarning(lcAudio) << "进程退出时仍有" << stillRunning
                           << "个音频采集线程未结束，已随进程一起回收";
    }
}

bool AudioLoopback::start(AudioFrameCallback callback, QString* error, AudioStartError* errorCode)
{
    if (errorCode != nullptr)
    {
        *errorCode = AudioStartError::None;
    }

    // 先回收已经自己结束的待回收线程，避免「弃掉的线程永远不释放」
    if (reclaimFinishedWorkers() > 0)
    {
        // 还有线程没退出：它仍占着一个 WASAPI 会话，此时不能再开第二个
        if (error != nullptr)
        {
            *error = QStringLiteral("上一次音频采集线程仍未退出，无法开启第二个采集会话");
        }
        if (errorCode != nullptr)
        {
            *errorCode = AudioStartError::PreviousThreadStuck;
        }
        qCWarning(lcAudio) << "AudioLoopback::start 被拒绝：上一次采集线程仍未退出";
        return false;
    }

    if (m_worker != nullptr)
    {
        // 采集线程在：要和 isActive() 的语义保持一致。
        // 设备正常的拒绝原因（已在运行）和「设备正在重开、isActive() 短暂为 false」
        // 必须分开报，否则按 !isActive() 重试的调用方会每秒撞一次误导性的错误
        if (isActive())
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("音频采集已在运行，更换回调需要先 stop()");
            }
            if (errorCode != nullptr)
            {
                *errorCode = AudioStartError::AlreadyRunning;
            }
            qCWarning(lcAudio) << "AudioLoopback::start 在运行中被再次调用，已拒绝";
        }
        else
        {
            if (error != nullptr)
            {
                *error = QStringLiteral(
                    "音频设备正在重开（输出设备切换中），无需重复 start()，等待自动恢复即可");
            }
            if (errorCode != nullptr)
            {
                *errorCode = AudioStartError::DeviceReopening;
            }
            qCInfo(lcAudio) << "AudioLoopback::start 时设备正在重开，提示调用方等待恢复";
        }
        return false;
    }
    if (!callback)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("音频采集回调为空");
        }
        if (errorCode != nullptr)
        {
            *errorCode = AudioStartError::NoCallback;
        }
        qCWarning(lcAudio) << "AudioLoopback::start 收到空回调，拒绝启动";
        return false;
    }

    std::shared_ptr<AudioLoopbackWorker> worker =
        std::make_shared<AudioLoopbackWorker>(std::move(callback));
    worker->start();

    QString workerError;
    if (!worker->waitForInit(&workerError))
    {
        // 初始化失败时线程不进入采集循环，自己就结束了，这里只负责回收
        shutdownWorker(worker);
        if (error != nullptr)
        {
            *error = workerError;
        }
        if (errorCode != nullptr)
        {
            *errorCode = AudioStartError::NoDeviceOrInit;
        }
        qCWarning(lcAudio).noquote() << "音频回环采集启动失败：" << workerError;
        return false;
    }

    m_worker = std::move(worker);
    return true;
}

void AudioLoopback::stop()
{
    if (m_worker != nullptr)
    {
        const std::shared_ptr<AudioLoopbackWorker> worker = std::move(m_worker);
        m_worker.reset();
        shutdownWorker(worker);
    }

    // 把已经自己结束的待回收线程释放掉（真正的回收点之一）
    reclaimFinishedWorkers();
}

void AudioLoopback::shutdownWorker(const std::shared_ptr<AudioLoopbackWorker>& worker)
{
    if (worker == nullptr)
    {
        return;
    }

    // 先关回调使能（requestStop 内部），再等在途回调退出，最后等线程结束：
    // 三者都满足，"stop() 返回后不会再有回调" 才真正成立
    worker->requestStop();
    const std::shared_ptr<AudioCallbackGuard> guard = worker->callbackGuard();
    const bool callbacksIdle = guard == nullptr || guard->waitForIdle(kCallbackIdleTimeoutMs);
    const bool joined = worker->wait(QDeadlineTimer(kStopTimeoutMs));

    if (!joined)
    {
        // 线程还在跑（轮询间隔只有 5 ms，正常不会发生）：挂到待回收列表等它自己结束，
        // 既避免析构运行中的 QThread，也不会永久泄漏
        qCWarning(lcAudio) << "音频采集线程未在超时内退出，已挂起到待回收列表";
        if (!callbacksIdle)
        {
            qCWarning(lcAudio) << "音频帧回调在等待窗口内没有返回（采集线程仍在运行）";
        }
        parkWorkerForReclaim(worker);
        return;
    }

    // 线程已退出：不可能还有在途回调。若守卫仍报告有在途回调，那是实现异常，
    // 单独记一条诊断，不要说成「线程退出前还在回调」这种自相矛盾的话
    if (!callbacksIdle)
    {
        qCWarning(lcAudio) << "采集线程已退出，但回调守卫仍报告有在途回调（疑似实现异常）";
    }
}

bool AudioLoopback::isActive() const
{
    // 线程存活还不够：设备正在重开的那一瞬间采集客户端为空，
    // 这时对外报告「未采集」，小部件才会显示空态而不是粘住最后一帧
    return m_worker != nullptr && m_worker->channelCount() > 0;
}

QString AudioLoopback::deviceId() const
{
    return m_worker != nullptr ? m_worker->deviceId() : QString();
}

qreal AudioLoopback::sampleRate() const
{
    return m_worker != nullptr ? m_worker->sampleRate() : 0.0;
}

qint32 AudioLoopback::channelCount() const
{
    return m_worker != nullptr ? m_worker->channelCount() : 0;
}

bool sampleFormatFromMixFormat(quint32 formatTag, quint16 bitsPerSample, quint32 subFormatTag,
                               AudioSampleFormat* sampleFormat)
{
    if (sampleFormat == nullptr)
    {
        return false;
    }

    // 可扩展格式把真实格式放在 SubFormat 的前 4 字节：1 = PCM，3 = IEEE float
    const quint32 tag = formatTag == kWaveFormatExtensible ? subFormatTag : formatTag;
    if (tag == kSubFormatIeeeFloat && bitsPerSample == 32)
    {
        *sampleFormat = AudioSampleFormat::Float32;
        return true;
    }
    if (tag == kSubFormatPcm && bitsPerSample == 16)
    {
        *sampleFormat = AudioSampleFormat::Int16;
        return true;
    }
    if (tag == kSubFormatPcm && bitsPerSample == 32)
    {
        *sampleFormat = AudioSampleFormat::Int32;
        return true;
    }
    return false;
}

void mixToMono(const quint8* data, quint32 frameCount, quint32 channels, AudioSampleFormat format,
               QList<float>* output)
{
    if (output == nullptr)
    {
        return;
    }

    const qsizetype count = static_cast<qsizetype>(frameCount);
    output->resize(count);
    if (data == nullptr || frameCount == 0)
    {
        output->fill(0.0F);
        return;
    }

    // 多声道只取前两声道求均值：中置与环绕声道电平差异大，全部平均会把主音量压得过低。
    // channels 为 0 是异常输入，按单声道处理，避免除以 0 或越界读。
    const quint32 frameChannels = channels >= 1 ? channels : 1;
    const quint32 usedChannels = frameChannels >= 2 ? 2 : 1;
    const qreal scale = 1.0 / static_cast<qreal>(usedChannels);

    switch (format)
    {
        case AudioSampleFormat::Float32:
        {
            const auto* samples = reinterpret_cast<const float*>(data);
            for (quint32 frame = 0; frame < frameCount; ++frame)
            {
                qreal sum = 0.0;
                for (quint32 channel = 0; channel < usedChannels; ++channel)
                {
                    sum += static_cast<qreal>(samples[frame * frameChannels + channel]);
                }
                (*output)[static_cast<qsizetype>(frame)] = static_cast<float>(sum * scale);
            }
            break;
        }
        case AudioSampleFormat::Int16:
        {
            const auto* samples = reinterpret_cast<const qint16*>(data);
            for (quint32 frame = 0; frame < frameCount; ++frame)
            {
                qreal sum = 0.0;
                for (quint32 channel = 0; channel < usedChannels; ++channel)
                {
                    sum += static_cast<qreal>(samples[frame * frameChannels + channel]);
                }
                // 16 位 PCM 满幅是 32768，换算成 -1..1
                (*output)[static_cast<qsizetype>(frame)] =
                    static_cast<float>(sum * scale / 32768.0);
            }
            break;
        }
        case AudioSampleFormat::Int32:
        {
            const auto* samples = reinterpret_cast<const qint32*>(data);
            for (quint32 frame = 0; frame < frameCount; ++frame)
            {
                qreal sum = 0.0;
                for (quint32 channel = 0; channel < usedChannels; ++channel)
                {
                    sum += static_cast<qreal>(samples[frame * frameChannels + channel]);
                }
                // 32 位 PCM 满幅是 2^31
                (*output)[static_cast<qsizetype>(frame)] =
                    static_cast<float>(sum * scale / 2147483648.0);
            }
            break;
        }
    }
}
}  // namespace my_dock::win
