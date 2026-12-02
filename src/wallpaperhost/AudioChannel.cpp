/**
 * @file   AudioChannel.cpp
 * @brief  壁纸音轨通道实现（责任边界与降级规则见头文件）。
 *
 * @details
 * 单线程流水线：等水位 → 解码一段 → 推给渲染端。等待用 `QWaitCondition`（带超时），
 * 因此暂停、停止、换设备都能立即响应，也不会忙等 CPU。
 *
 * 缓冲水位取「半秒」：壁纸音轨对延迟不敏感，水位高一点更抗解码抖动；渲染端内部还有
 * 1 秒环形缓冲与欠载补静音，两层都有上界，不会无限攒延迟。
 */
#include <QDeadlineTimer>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QWaitCondition>
#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

#include "wallpaper/media/AudioDecoder.hpp"
#include "wallpaperhost/AudioChannel.hpp"
#include "win/audio/AudioRender.hpp"

Q_LOGGING_CATEGORY(lcAudioChannel, "mydock.wallpaper.audio.channel")

namespace my_dock::wallpaperhost
{
namespace
{
/// 待播水位（占采样率的比例）：低于它就不再等、继续解码。
constexpr qint32 kQueuedTargetDivisor = 2;
/// 水位已满时的等待时间（毫秒）：20ms 约等于「再解一段」的粒度。
constexpr qint32 kFullBufferWaitMs = 20;
/// 暂停时的等待时间（毫秒）。
constexpr qint32 kPausedWaitMs = 50;
/// 设备丢失后重建的退避（毫秒）。
constexpr qint32 kDeviceRetryMs = 1000;
/// 设备反复重建失败的上限：超过就放弃，等下一次 `start()`。
constexpr qint32 kMaxDeviceRebuilds = 3;
}  // namespace

/**
 * @brief `AudioChannel` 的实现：线程、解码器与渲染端。
 */
struct AudioChannel::Impl
{
    /**
     * @brief 打开渲染设备并按它的混音格式打开解码器。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool openPipeline(QString* error)
    {
        QString renderError;
        if (!render.start(&renderError))
        {
            if (error != nullptr)
            {
                *error = renderError;
            }
            return false;
        }
        wallpaper::media::AudioDecoder::Options options;
        options.sampleRate = render.sampleRate();
        options.channels = render.channelCount();
        options.loop = true;
        QString decodeError;
        if (!decoder.open(path, options, &decodeError))
        {
            // 没有音轨 / 解码失败都算「这个壁纸没有声音」，只记日志
            render.stop();
            if (error != nullptr)
            {
                *error = decodeError;
            }
            return false;
        }
        render.setVolume(static_cast<qreal>(volume.load(std::memory_order_relaxed)) / 100.0);
        return true;
    }

    /// @brief 释放渲染端与解码器（幂等）。
    void closePipeline()
    {
        decoder.close();
        render.stop();
    }

    /**
     * @brief 等一段可中断的睡眠：暂停、停止、换设备都能提前唤醒。
     * @param milliseconds 最长等待毫秒数。
     */
    void sleepFor(qint32 milliseconds)
    {
        QMutexLocker locker(&mutex);
        condition.wait(&mutex, static_cast<unsigned long>(std::max<qint32>(1, milliseconds)));
    }

    /**
     * @brief 停止并回收音频线程（调用方必须持有 lifecycleMutex）。
     * @note 等待上限是 `kAudioChannelStopTimeoutMs`：超时只告警并放弃这个 `QThread` 对象，
     *       绝不析构仍在运行的线程。
     */
    void stopThread()
    {
        {
            QMutexLocker locker(&mutex);
            stopRequested = true;
            condition.wakeAll();
        }
        if (thread != nullptr)
        {
            if (!thread->wait(static_cast<unsigned long>(kAudioChannelStopTimeoutMs)))
            {
                qCWarning(lcAudioChannel)
                    << "audio channel thread did not exit in time, leaking it";
                thread->setParent(nullptr);
            }
            else
            {
                delete thread;
            }
            thread = nullptr;
        }
        active = false;
    }

    /**
     * @brief 通知 `start()` 初始化结果（调用方必须持有 mutex）。
     * @param ok 是否成功。
     * @param message 失败原因。
     */
    void publishStart(bool ok, const QString& message)
    {
        startFinished = true;
        startOk = ok;
        if (!ok)
        {
            startError = message;
        }
        condition.wakeAll();
    }

    /// 音频线程主体。
    void run();

    QMutex lifecycleMutex;                   ///< 串行化 start() / stop()
    QString path;                            ///< 当前音轨文件
    std::atomic<qint32> volume{70};          ///< 音量百分比
    std::atomic<bool> paused{false};         ///< 是否暂停
    std::atomic<bool> stopRequested{false};  ///< 请求停止
    std::atomic<bool> active{false};         ///< 是否在出声
    QThread* thread{nullptr};                ///< 音频线程

    QMutex mutex;               ///< 保护启动握手与等待
    QWaitCondition condition;   ///< 唤醒音频线程 / 通知 start()
    bool startFinished{false};  ///< 初始化是否已结束
    bool startOk{false};        ///< 初始化是否成功
    QString startError;         ///< 失败原因

    win::AudioRender render;                 ///< WASAPI 输出
    wallpaper::media::AudioDecoder decoder;  ///< FFmpeg 解码
};

void AudioChannel::Impl::run()
{
    QString openError;
    const bool opened = openPipeline(&openError);
    {
        QMutexLocker locker(&mutex);
        publishStart(opened, openError);
    }
    if (!opened)
    {
        return;
    }
    active = true;
    qCInfo(lcAudioChannel) << "audio channel started:" << path << render.sampleRate() << "Hz"
                           << render.channelCount() << "ch";

    qint32 rebuilds = 0;
    while (!stopRequested.load(std::memory_order_relaxed))
    {
        if (!render.isActive())
        {
            // 设备被拔 / 默认设备切换：重建「设备 + 解码器」，次数有上限
            closePipeline();
            sleepFor(kDeviceRetryMs);
            if (stopRequested.load(std::memory_order_relaxed))
            {
                break;
            }
            if (++rebuilds > kMaxDeviceRebuilds)
            {
                qCWarning(lcAudioChannel) << "audio device keeps failing, giving up";
                break;
            }
            QString rebuildError;
            if (!openPipeline(&rebuildError))
            {
                qCWarning(lcAudioChannel).noquote()
                    << "audio device rebuild failed:" << rebuildError;
                sleepFor(kDeviceRetryMs);
                continue;
            }
            rebuilds = 0;
            continue;
        }

        if (paused.load(std::memory_order_relaxed))
        {
            sleepFor(kPausedWaitMs);
            continue;
        }

        const qint32 target = std::max<qint32>(1, render.sampleRate() / kQueuedTargetDivisor);
        if (render.queuedFrames() >= target)
        {
            sleepFor(kFullBufferWaitMs);
            continue;
        }

        QString decodeError;
        std::optional<wallpaper::media::AudioChunk> chunk = decoder.nextChunk(&decodeError);
        if (!chunk.has_value())
        {
            // 循环模式下只有「空音轨 / 数据损坏」会走到这里：停止出声，视频照常
            qCWarning(lcAudioChannel).noquote()
                << "audio decode ended, stopping channel:" << decodeError;
            break;
        }
        render.pushSamples(reinterpret_cast<const float*>(chunk->samples.constData()),
                           chunk->frames);
    }

    active = false;
    closePipeline();
    qCInfo(lcAudioChannel) << "audio channel stopped";
}

AudioChannel::AudioChannel() : m_impl(std::make_unique<Impl>())
{
}

AudioChannel::~AudioChannel()
{
    stop();
}

bool AudioChannel::start(const QString& path, qint32 volumePercent, QString* error)
{
    const QMutexLocker lifecycle(&m_impl->lifecycleMutex);
    m_impl->stopThread();
    {
        QMutexLocker locker(&m_impl->mutex);
        m_impl->path = path;
        m_impl->volume = std::clamp<qint32>(volumePercent, 0, 100);
        m_impl->paused = false;
        m_impl->stopRequested = false;
        m_impl->active = false;
        m_impl->startFinished = false;
        m_impl->startOk = false;
        m_impl->startError.clear();
    }
    m_impl->thread = QThread::create(
        [impl = m_impl.get()]()
        {
            impl->run();
        });
    if (m_impl->thread == nullptr)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("创建音频线程失败");
        }
        return false;
    }
    m_impl->thread->start();

    bool finished = false;
    bool ok = false;
    QString message;
    {
        QMutexLocker locker(&m_impl->mutex);
        QDeadlineTimer deadline(kAudioChannelStartTimeoutMs);
        while (!m_impl->startFinished && !deadline.hasExpired())
        {
            m_impl->condition.wait(&m_impl->mutex, deadline);
        }
        finished = m_impl->startFinished;
        ok = m_impl->startOk;
        // 在锁内拷出原因：超时后音频线程仍可能改写 startError
        message = finished ? m_impl->startError : QStringLiteral("音频通道初始化超时");
    }
    if (!finished || !ok)
    {
        if (error != nullptr)
        {
            *error = message;
        }
        m_impl->stopThread();
        return false;
    }
    return true;
}

void AudioChannel::stop()
{
    const QMutexLocker lifecycle(&m_impl->lifecycleMutex);
    m_impl->stopThread();
}

bool AudioChannel::isActive() const
{
    return m_impl->active.load(std::memory_order_relaxed);
}

void AudioChannel::setVolume(qint32 volumePercent)
{
    const qint32 clamped = std::clamp<qint32>(volumePercent, 0, 100);
    m_impl->volume = clamped;
    m_impl->render.setVolume(static_cast<qreal>(clamped) / 100.0);
}

void AudioChannel::setPaused(bool paused)
{
    m_impl->paused = paused;
    // 唤醒可能在长等待里的音频线程，让暂停立刻生效
    QMutexLocker locker(&m_impl->mutex);
    m_impl->condition.wakeAll();
}

qint64 AudioChannel::underrunFrames() const
{
    return m_impl->render.underrunFrames();
}
}  // namespace my_dock::wallpaperhost