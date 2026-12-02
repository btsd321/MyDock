/**
 * @file   AudioRender.cpp
 * @brief  WASAPI 共享模式音频渲染实现（判据与生命周期见头文件）。
 *
 * @details
 * 音频线程跑在 `QThread` 里（与 `AudioLoopbackWorker` 一致，符合仓库「Qt 模块用 QThread」的约定），
 * 做三件事：打开默认渲染设备、按设备混音格式初始化事件驱动的流、在
 * `WaitForMultipleObjects`（数据事件 + 唤醒事件）上等「系统要数据」或「调用方要求停止」。
 * 所有 WASAPI 调用都在这条线程上完成（COM 对象有公寓亲和性），因此本类不要求调用线程先初始化 COM。
 *
 * 待播数据放在一个 float32 交织的环形缓冲里：解码线程 `pushSamples()` 写入，音频线程按
 * 设备格式与音量转换后写进 `IAudioRenderClient`；缓冲不够就补静音并计数，绝不让音频线程
 * 阻塞解码或出帧。
 *
 * @note 设备切换不自动重开：`AudioChannel` 发现 `isActive()` 变 false 后 `stop()` + `start()`，
 *       本类只对「当前这台设备」负责；读写设备返回 `AUDCLNT_E_DEVICE_INVALIDATED` 时主动结束线程。
 */
#include <QDeadlineTimer>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QVector>
#include <QWaitCondition>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

// clang-format off
// windows.h 必须先于 mmdeviceapi.h / audioclient.h，且不能被 clang-format 重排；
// NOMINMAX 必须在**任何**会带进 windows.h 的头（包括 wrl/client.h）之前定义，
// 否则 <algorithm> 里的 std::min/std::max 会被同名宏顶掉
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>
// clang-format on

#include "win/audio/AudioLoopback.hpp"  // AudioSampleFormat / sampleFormatFromMixFormat
#include "win/audio/AudioRender.hpp"
#include "win/common/ComApartment.hpp"
#include "win/common/Win32ErrorText.hpp"

Q_LOGGING_CATEGORY(lcAudioRender, "mydock.win.audio.render")

namespace my_dock::win
{
namespace
{
/// 请求的共享模式缓冲区时长（100ns）：100ms。壁纸音轨对延迟不敏感，缓冲大一点更抗抖动。
constexpr REFERENCE_TIME kRequestedBufferDuration = 100LL * 10000;
/// `WAVEFORMATEXTENSIBLE` 的 cbSize 下限（22 字节扩展部分）。
constexpr quint16 kExtensibleFormatSize = 22;
/// 等设备的单次超时（毫秒）：既保证 stop() 及时响应，又不空转 CPU。
constexpr DWORD kWaitSliceMs = 50;

/**
 * @brief 解析设备混音格式。
 * @param mix `GetMixFormat` 返回的格式。
 * @param sampleRate 输出：采样率。
 * @param channels 输出：声道数。
 * @param sampleFormat 输出：采样格式。
 * @return 字段齐全且格式受支持返回 true。
 */
bool parseMixFormat(const WAVEFORMATEX& mix, qint32* sampleRate, qint32* channels,
                    AudioSampleFormat* sampleFormat)
{
    if (sampleRate == nullptr || channels == nullptr || sampleFormat == nullptr ||
        mix.nChannels == 0 || mix.nSamplesPerSec == 0)
    {
        return false;
    }
    quint32 subFormatTag = 0;
    if (mix.wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        if (mix.cbSize < kExtensibleFormatSize)
        {
            return false;
        }
        const auto* extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(&mix);
        subFormatTag = extensible->SubFormat.Data1;
    }
    if (!sampleFormatFromMixFormat(mix.wFormatTag, mix.wBitsPerSample, subFormatTag, sampleFormat))
    {
        return false;
    }
    *sampleRate = static_cast<qint32>(mix.nSamplesPerSec);
    *channels = static_cast<qint32>(mix.nChannels);
    return true;
}
}  // namespace

/**
 * @brief `AudioRender` 的实现：音频线程、设备与环形缓冲。
 */
struct AudioRender::Impl
{
    /**
     * @brief 析构：停止并回收音频线程。
     * @note 这里直接调用 `stopThread()`：`~AudioRender()` 已经持有类级互斥量，
     *       而且这份实现此时只可能被本对象与（可能卡住的）音频线程持有。
     */
    ~Impl()
    {
        stopThread();
    }

    /**
     * @brief 音频线程主体：打开设备、启动流、按事件填数据，直到停止或设备失效。
     */
    void threadMain();

    /**
     * @brief 停止并回收音频线程；正常退出时清空设备状态与待播缓冲。
     * @note 等待上限是 `kAudioRenderStopTimeoutMs`。超时说明线程卡在驱动里：置 `abandoned`
     *       并**保留**所有状态（线程还在用它们），绝不析构仍在运行的线程；下一次 `start()`
     *       会换一份全新实现，旧状态随卡住的线程一起释放。
     */
    void stopThread();

    /**
     * @brief 通知 `start()` 初始化已结束并广播（调用方必须持有 statusMutex）。
     * @param ok 是否成功。
     * @param message 失败原因，成功时为空。
     */
    void publishInit(bool ok, const QString& message)
    {
        initFinished = true;
        initOk = ok;
        if (!ok)
        {
            error = message;
        }
        statusChanged.wakeAll();
    }

    /**
     * @brief 初始化失败的统一出口：发布原因并释放已创建的事件。
     * @param message 失败原因。
     * @param dataEvent 已创建的数据事件，可为空。
     * @param wake 已创建的唤醒事件，可为空。
     */
    void fail(const QString& message, HANDLE dataEvent, HANDLE wake)
    {
        if (dataEvent != nullptr)
        {
            CloseHandle(dataEvent);
        }
        if (wake != nullptr)
        {
            CloseHandle(wake);
        }
        const QMutexLocker locker(&statusMutex);
        publishInit(false, message);
    }

    /**
     * @brief 按设备格式把环形缓冲里的数据写进系统缓冲区。
     * @param destination 目标缓冲区（由 `IAudioRenderClient::GetBuffer` 给出）。
     * @param frames 要写的帧数。
     */
    void writeFrames(quint8* destination, qint32 frames);

    /**
     * @brief 从环形缓冲取出一段 float 采样（不足部分补 0 并累计欠载）。
     * @param destination 目标缓冲区，至少 `frames * ringChannels` 个 float。
     * @param frames 要取的帧数。
     * @return 取数成功返回 true；环未就绪（未启动 / 已停止）返回 false。
     * @note 声道数在 `bufferMutex` 下从 `ringChannels` 读取：它与 `ring` 由同一把锁维护，
     *       调用方不该用设备侧的 `channels` 当步长（两者在不同锁下更新，可能短暂不一致）。
     */
    bool pullFrames(float* destination, qint32 frames);

    bool abandoned{false};                   ///< 线程卡住过：这份实现不可再复用
    QThread* thread{nullptr};                ///< 音频线程
    std::atomic<bool> stopRequested{false};  ///< 请求退出
    std::atomic<bool> active{false};         ///< 流是否已启动
    QMutex statusMutex;                      ///< 保护 init / 格式 / deviceId / wakeEvent
    QWaitCondition statusChanged;            ///< start() 等初始化结果
    bool initFinished{false};                ///< 初始化是否已结束
    bool initOk{false};                      ///< 初始化是否成功
    QString error;                           ///< 失败原因
    HANDLE wakeEvent{nullptr};               ///< 唤醒音频线程的事件（音频线程创建/关闭）

    qint32 sampleRate{0};                                        ///< 设备混音采样率
    qint32 channels{0};                                          ///< 设备混音声道数
    AudioSampleFormat sampleFormat{AudioSampleFormat::Float32};  ///< 设备采样格式
    QString deviceId;                                            ///< 设备端点 id

    QMutex bufferMutex;           ///< 保护环形缓冲与 ringChannels
    QVector<float> ring;          ///< float32 交织样本
    qint32 ringChannels{0};       ///< 环里的声道数：与 ring 一起更新，写入端只认它
    qsizetype capacityFrames{0};  ///< 环形缓冲容量（帧）
    qsizetype writeFrame{0};      ///< 下一个写入位置（帧）
    qsizetype usedFrames{0};      ///< 已占用帧数
    std::vector<float> scratch;   ///< 音频线程的取数暂存（避免每次回调分配）

    std::atomic<qint64> droppedFrames{0};   ///< 缓冲满丢弃的帧数
    std::atomic<qint64> underrunFrames{0};  ///< 欠载补静音的帧数
    std::atomic<float> volume{1.0F};        ///< 0..1 音量
};

void AudioRender::Impl::threadMain()
{
    // 音频线程自建 MTA 公寓：COM 对象有公寓亲和性，不能借调用线程的公寓
    const ComApartment apartment(ComApartment::Model::MultiThreaded);
    if (!apartment.usable())
    {
        const QMutexLocker locker(&statusMutex);
        publishInit(false, QStringLiteral("音频线程的 COM 初始化失败"));
        return;
    }

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(&enumerator));
    if (FAILED(result))
    {
        const QMutexLocker locker(&statusMutex);
        publishInit(
            false,
            QStringLiteral("创建设备枚举器失败：%1").arg(hresultHex(static_cast<qint32>(result))));
        return;
    }

    Microsoft::WRL::ComPtr<IMMDevice> device;
    result = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(result))
    {
        const QMutexLocker locker(&statusMutex);
        publishInit(false, QStringLiteral("没有可用的默认音频输出设备"));
        return;
    }

    Microsoft::WRL::ComPtr<IAudioClient> client;
    result = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
    if (FAILED(result))
    {
        const QMutexLocker locker(&statusMutex);
        publishInit(
            false,
            QStringLiteral("激活音频客户端失败：%1").arg(hresultHex(static_cast<qint32>(result))));
        return;
    }

    WAVEFORMATEX* mixFormat = nullptr;
    result = client->GetMixFormat(&mixFormat);
    if (FAILED(result) || mixFormat == nullptr)
    {
        const QMutexLocker locker(&statusMutex);
        publishInit(false, QStringLiteral("读取混音格式失败"));
        return;
    }

    qint32 deviceRate = 0;
    qint32 deviceChannels = 0;
    AudioSampleFormat deviceFormat = AudioSampleFormat::Float32;
    const bool formatOk = parseMixFormat(*mixFormat, &deviceRate, &deviceChannels, &deviceFormat);

    // Initialize 必须在释放 mixFormat 之前调用：WASAPI 在调用期间读取这份格式
    result = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                kRequestedBufferDuration, 0, mixFormat, nullptr);
    CoTaskMemFree(mixFormat);
    mixFormat = nullptr;
    if (!formatOk)
    {
        const QMutexLocker locker(&statusMutex);
        publishInit(false, QStringLiteral("设备混音格式不受支持"));
        return;
    }
    if (FAILED(result))
    {
        const QMutexLocker locker(&statusMutex);
        publishInit(
            false,
            QStringLiteral("初始化音频流失败：%1").arg(hresultHex(static_cast<qint32>(result))));
        return;
    }

    Microsoft::WRL::ComPtr<IAudioRenderClient> render;
    result = client->GetService(IID_PPV_ARGS(&render));
    if (FAILED(result))
    {
        const QMutexLocker locker(&statusMutex);
        publishInit(
            false,
            QStringLiteral("获取渲染接口失败：%1").arg(hresultHex(static_cast<qint32>(result))));
        return;
    }

    HANDLE dataEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (dataEvent == nullptr || wake == nullptr)
    {
        fail(QStringLiteral("创建音频事件失败"), dataEvent, wake);
        return;
    }
    result = client->SetEventHandle(dataEvent);
    if (FAILED(result))
    {
        fail(QStringLiteral("设置音频事件失败：%1").arg(hresultHex(static_cast<qint32>(result))),
             dataEvent, wake);
        return;
    }

    UINT32 bufferFrames = 0;
    result = client->GetBufferSize(&bufferFrames);
    if (FAILED(result) || bufferFrames == 0)
    {
        fail(QStringLiteral("读取音频缓冲尺寸失败"), dataEvent, wake);
        return;
    }

    // 待播环按「设备缓冲 + 一段余量」分配：太小会被解码抖动打断，太大会攒延迟
    const qsizetype wantedFrames =
        std::max<qsizetype>(static_cast<qsizetype>(bufferFrames),
                            static_cast<qsizetype>(deviceRate) * kAudioRenderBufferMs / 1000);
    {
        const QMutexLocker bufferLocker(&bufferMutex);
        capacityFrames = wantedFrames;
        usedFrames = 0;
        writeFrame = 0;
        ringChannels = deviceChannels;
        ring.assign(capacityFrames * deviceChannels, 0.0F);
    }
    scratch.assign(
        static_cast<std::size_t>(bufferFrames) * static_cast<std::size_t>(deviceChannels), 0.0F);
    droppedFrames = 0;
    underrunFrames = 0;

    result = client->Start();
    if (FAILED(result))
    {
        fail(QStringLiteral("启动音频流失败：%1").arg(hresultHex(static_cast<qint32>(result))),
             dataEvent, wake);
        return;
    }
    active = true;

    LPWSTR rawId = nullptr;
    QString startedDeviceId;
    if (SUCCEEDED(device->GetId(&rawId)) && rawId != nullptr)
    {
        startedDeviceId = QString::fromWCharArray(rawId);
        CoTaskMemFree(rawId);
    }

    // 最后才登记设备信息与唤醒事件并通知 start()：那一刻起 stop() 才能叫醒本线程
    {
        const QMutexLocker locker(&statusMutex);
        sampleRate = deviceRate;
        channels = deviceChannels;
        sampleFormat = deviceFormat;
        deviceId = startedDeviceId;
        wakeEvent = wake;
        publishInit(true, QString());
    }
    qCInfo(lcAudioRender) << "audio render started, device" << startedDeviceId << deviceRate << "Hz"
                          << deviceChannels << "ch, buffer" << bufferFrames << "frames";

    const HANDLE handles[2] = {dataEvent, wake};
    while (!stopRequested.load(std::memory_order_relaxed))
    {
        const DWORD waitResult = WaitForMultipleObjects(2, handles, FALSE, kWaitSliceMs);
        if (waitResult == WAIT_OBJECT_0 + 1)
        {
            break;
        }
        if (waitResult != WAIT_OBJECT_0)
        {
            continue;  // 超时或事件错误：回到循环顶部重新判断停止标志
        }

        UINT32 padding = 0;
        const HRESULT paddingResult = client->GetCurrentPadding(&padding);
        if (FAILED(paddingResult))
        {
            if (paddingResult == AUDCLNT_E_DEVICE_INVALIDATED)
            {
                // 默认设备被拔/切换：结束本线程，由调用方重新 start()（换设备重新取混音格式）
                qCWarning(lcAudioRender) << "audio device invalidated, stopping";
                break;
            }
            continue;
        }
        const UINT32 available = bufferFrames > padding ? bufferFrames - padding : 0;
        if (available == 0)
        {
            continue;
        }
        BYTE* destination = nullptr;
        const HRESULT bufferResult = render->GetBuffer(available, &destination);
        if (FAILED(bufferResult) || destination == nullptr)
        {
            if (bufferResult == AUDCLNT_E_DEVICE_INVALIDATED)
            {
                qCWarning(lcAudioRender) << "audio device invalidated on GetBuffer, stopping";
                break;
            }
            continue;
        }
        writeFrames(destination, static_cast<qint32>(available));
        render->ReleaseBuffer(available, 0);
    }

    active = false;
    client->Stop();
    {
        // wakeEvent 由本线程创建与关闭：清空时要持锁，避免 stop() 在关闭后 SetEvent
        const QMutexLocker locker(&statusMutex);
        wakeEvent = nullptr;
    }
    CloseHandle(dataEvent);
    CloseHandle(wake);
    qCInfo(lcAudioRender) << "audio render stopped";
}

void AudioRender::Impl::stopThread()
{
    {
        const QMutexLocker locker(&statusMutex);
        stopRequested = true;
        if (wakeEvent != nullptr)
        {
            SetEvent(wakeEvent);
        }
    }
    if (thread != nullptr)
    {
        // 等待上限内没退出说明卡在驱动调用里：放弃这份实现（状态不清空，线程还在用），
        // 由下一次 start() 换一份全新的；旧线程结束后自己释放它持有的共享状态
        if (!thread->wait(static_cast<unsigned long>(kAudioRenderStopTimeoutMs)))
        {
            qCWarning(lcAudioRender) << "audio thread did not exit in time, abandoning it";
            abandoned = true;
            thread = nullptr;
            return;
        }
        delete thread;
        thread = nullptr;
    }
    if (abandoned)
    {
        // 之前卡住过：不再清空、也不复用这份状态
        return;
    }
    active = false;
    {
        const QMutexLocker locker(&statusMutex);
        sampleRate = 0;
        channels = 0;
        sampleFormat = AudioSampleFormat::Float32;
        deviceId.clear();
    }
    {
        const QMutexLocker bufferLocker(&bufferMutex);
        capacityFrames = 0;
        usedFrames = 0;
        writeFrame = 0;
        ringChannels = 0;
        ring.clear();
    }
    scratch.clear();
}

bool AudioRender::Impl::pullFrames(float* destination, qint32 frames)
{
    if (destination == nullptr || frames <= 0)
    {
        return false;
    }
    const QMutexLocker locker(&bufferMutex);
    const qint32 channelCount = ringChannels;
    if (channelCount <= 0 || ring.isEmpty() || capacityFrames <= 0)
    {
        return false;
    }
    const qsizetype capacity = std::max<qsizetype>(1, capacityFrames);
    const qsizetype take = std::min<qsizetype>(static_cast<qsizetype>(frames), usedFrames);
    qsizetype readFrame = ((writeFrame - usedFrames) % capacity + capacity) % capacity;
    for (qsizetype frame = 0; frame < take; ++frame)
    {
        for (qsizetype channel = 0; channel < channelCount; ++channel)
        {
            destination[frame * channelCount + channel] =
                ring.at(readFrame * channelCount + channel);
        }
        readFrame = (readFrame + 1) % capacity;
    }
    usedFrames -= take;
    if (take < static_cast<qsizetype>(frames))
    {
        // 欠载：剩余部分补静音，并累计诊断计数
        underrunFrames.fetch_add(static_cast<qint64>(frames) - static_cast<qint64>(take),
                                 std::memory_order_relaxed);
        std::fill(destination + take * channelCount,
                  destination + static_cast<qsizetype>(frames) * channelCount, 0.0F);
    }
    return true;
}

void AudioRender::Impl::writeFrames(quint8* destination, qint32 frames)
{
    if (destination == nullptr || frames <= 0 || channels <= 0)
    {
        return;
    }
    const qsizetype channelCount = channels;
    const qsizetype sampleCount = static_cast<qsizetype>(frames) * channelCount;
    if (scratch.size() < static_cast<std::size_t>(sampleCount))
    {
        scratch.assign(static_cast<std::size_t>(sampleCount), 0.0F);
    }
    if (!pullFrames(scratch.data(), frames))
    {
        // 环未就绪或声道数对不上（设备刚被换掉）：这一拍整块补静音，不碰设备格式
        std::fill(scratch.begin(), scratch.begin() + sampleCount, 0.0F);
    }

    // 音量在采样域相乘：不写 ISimpleAudioVolume，用户仍可在系统混音器里单独调本进程
    const float gain = std::clamp(volume.load(std::memory_order_relaxed), 0.0F, 1.0F);
    switch (sampleFormat)
    {
        case AudioSampleFormat::Float32:
        {
            auto* samples = reinterpret_cast<float*>(destination);
            for (qsizetype index = 0; index < sampleCount; ++index)
            {
                samples[index] =
                    std::clamp(scratch[static_cast<std::size_t>(index)] * gain, -1.0F, 1.0F);
            }
            break;
        }
        case AudioSampleFormat::Int16:
        {
            auto* samples = reinterpret_cast<qint16*>(destination);
            for (qsizetype index = 0; index < sampleCount; ++index)
            {
                const double value =
                    std::clamp(static_cast<double>(scratch[static_cast<std::size_t>(index)]) * gain,
                               -1.0, 1.0);
                samples[index] = static_cast<qint16>(std::lround(value * 32767.0));
            }
            break;
        }
        case AudioSampleFormat::Int32:
        {
            auto* samples = reinterpret_cast<qint32*>(destination);
            for (qsizetype index = 0; index < sampleCount; ++index)
            {
                // 2147483647 不能写进 float（会被舍入成 2^31），一律用 double 算，避免满幅溢出
                const double value =
                    std::clamp(static_cast<double>(scratch[static_cast<std::size_t>(index)]) * gain,
                               -1.0, 1.0);
                samples[index] = static_cast<qint32>(std::llround(value * 2147483647.0));
            }
            break;
        }
    }
}

/**
 * @brief 构造渲染器：只建一个空实现，不做任何系统调用。
 */
AudioRender::AudioRender() : m_impl(std::make_shared<Impl>())
{
}

/**
 * @brief 析构：停止并释放设备。
 */
AudioRender::~AudioRender()
{
    stop();
}

void AudioRender::replaceImpl()
{
    // 卡住的线程仍然持有旧实现（它是 shared_ptr 的另一个持有者），这里只是换一份干净的
    m_impl = std::make_shared<Impl>();
}

/**
 * @brief 打开默认渲染设备并启动播放。
 * @param error 失败时写入可读原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool AudioRender::start(QString* error)
{
    const QMutexLocker lifecycle(&m_mutex);
    if (m_impl->abandoned)
    {
        replaceImpl();
    }
    if (m_impl->thread != nullptr)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("音频渲染已在运行");
        }
        return false;
    }
    {
        const QMutexLocker locker(&m_impl->statusMutex);
        m_impl->stopRequested = false;
        m_impl->active = false;
        m_impl->initFinished = false;
        m_impl->initOk = false;
        m_impl->error.clear();
    }
    // 线程持有共享状态：即使 join 超时、本对象被销毁，它也不会碰已释放的内存
    std::shared_ptr<Impl> shared = m_impl;
    QThread* thread = QThread::create(
        [shared]()
        {
            shared->threadMain();
        });
    if (thread == nullptr)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("创建音频线程失败");
        }
        return false;
    }
    m_impl->thread = thread;
    thread->start();

    // 等音频线程报告初始化结果：正常几毫秒，没有设备时也立刻失败
    bool finished = false;
    bool ok = false;
    QString message;
    {
        QMutexLocker locker(&m_impl->statusMutex);
        QDeadlineTimer deadline(kAudioRenderInitTimeoutMs);
        while (!m_impl->initFinished && !deadline.hasExpired())
        {
            m_impl->statusChanged.wait(&m_impl->statusMutex, deadline);
        }
        finished = m_impl->initFinished;
        ok = m_impl->initOk;
        // 在锁内把原因拷出来：超时后音频线程仍可能改写 m_impl->error
        message = m_impl->initFinished ? m_impl->error : QStringLiteral("音频线程初始化超时");
    }
    if (!finished || !ok)
    {
        if (error != nullptr)
        {
            *error = message;
        }
        m_impl->stopThread();  // 让可能还在跑的线程退出，避免下次 start() 看到非空线程
        if (m_impl->abandoned)
        {
            replaceImpl();
        }
        return false;
    }
    return true;
}

/**
 * @brief 停止播放并等待音频线程退出。
 */
void AudioRender::stop()
{
    const QMutexLocker lifecycle(&m_mutex);
    m_impl->stopThread();
    if (m_impl->abandoned)
    {
        replaceImpl();
    }
}

/**
 * @brief 是否打开且正在播放。
 * @return 音频线程存活且流已启动返回 true。
 */
bool AudioRender::isActive() const
{
    return m_impl->active.load(std::memory_order_relaxed);
}

/**
 * @brief 当前设备的混音采样率。
 * @return 采样率（Hz）；未启动或已停止时为 0。
 */
qint32 AudioRender::sampleRate() const
{
    const QMutexLocker locker(&m_impl->statusMutex);
    return m_impl->sampleRate;
}

/**
 * @brief 当前设备的混音声道数。
 * @return 声道数；未启动或已停止时为 0。
 */
qint32 AudioRender::channelCount() const
{
    const QMutexLocker locker(&m_impl->statusMutex);
    return m_impl->channels;
}

/**
 * @brief 设置音量。
 * @param volume 0..1（越界夹取）。
 */
void AudioRender::setVolume(qreal volume)
{
    const qreal clamped = std::clamp(volume, 0.0, 1.0);
    m_impl->volume.store(static_cast<float>(clamped), std::memory_order_relaxed);
}

/**
 * @brief 推入一段交织 float 采样。
 * @param samples 采样指针。
 * @param frames 帧数。
 */
void AudioRender::pushSamples(const float* samples, qint32 frames)
{
    if (samples == nullptr || frames <= 0)
    {
        return;
    }
    const QMutexLocker locker(&m_impl->bufferMutex);
    const qsizetype incoming = frames;
    // 环里的声道数与 ring 一起更新，只认 ringChannels：设备重启后声道数可能变，
    // 用设备侧的 channels 算步长会越界写
    const qsizetype channelCount = m_impl->ringChannels > 0 ? m_impl->ringChannels : 0;
    if (m_impl->capacityFrames <= 0 || channelCount <= 0 || m_impl->ring.isEmpty())
    {
        // 设备还没就绪 / 已停止：数据没有意义，直接丢掉
        m_impl->droppedFrames.fetch_add(incoming, std::memory_order_relaxed);
        return;
    }

    // 只保留最新的一段：壁纸音轨宁可跳一点，也不要越攒越延迟
    const qsizetype take = std::min(incoming, m_impl->capacityFrames);
    const qsizetype free = m_impl->capacityFrames - m_impl->usedFrames;
    if (take > free)
    {
        const qsizetype overflow = take - free;
        m_impl->usedFrames -= overflow;
        m_impl->droppedFrames.fetch_add(overflow, std::memory_order_relaxed);
    }
    const float* source = samples + (incoming - take) * channelCount;
    for (qsizetype frame = 0; frame < take; ++frame)
    {
        for (qsizetype channel = 0; channel < channelCount; ++channel)
        {
            m_impl->ring[m_impl->writeFrame * channelCount + channel] =
                source[frame * channelCount + channel];
        }
        m_impl->writeFrame = (m_impl->writeFrame + 1) % m_impl->capacityFrames;
    }
    m_impl->usedFrames += take;
}

/**
 * @brief 累计因缓冲不足被丢掉的帧数。
 * @return 帧数。
 */
qint64 AudioRender::droppedFrames() const
{
    return m_impl->droppedFrames.load(std::memory_order_relaxed);
}

/**
 * @brief 累计因缓冲欠载而补静音的帧数。
 * @return 帧数。
 */
qint64 AudioRender::underrunFrames() const
{
    return m_impl->underrunFrames.load(std::memory_order_relaxed);
}

/**
 * @brief 待播缓冲里现有的帧数（近似值）。
 * @return 帧数；未启动或已停止时为 0。
 */
qint32 AudioRender::queuedFrames() const
{
    const QMutexLocker locker(&m_impl->bufferMutex);
    return static_cast<qint32>(m_impl->usedFrames);
}

/**
 * @brief 当前设备的端点 id。
 * @return 设备 id 字符串；未启动或已停止时为空。
 */
QString AudioRender::deviceId() const
{
    const QMutexLocker locker(&m_impl->statusMutex);
    return m_impl->deviceId;
}
}  // namespace my_dock::win