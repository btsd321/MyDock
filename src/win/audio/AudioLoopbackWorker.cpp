/**
 * @file   AudioLoopbackWorker.cpp
 * @brief  WASAPI 回环采集线程的实现：COM 初始化、客户端生命周期、取帧与设备重开。
 *
 * @details
 * 采集线程自己以 MTA 模型初始化 COM 并申请 MMCSS「Pro Audio」优先级，所有 WASAPI 对象
 * 都在该线程内创建、使用、释放。主线程只做两件事：通过互斥量读设备信息、
 * 用条件变量唤醒/等待采集线程。
 *
 * 采集流程：`GetNextPacketSize` → `GetBuffer` → 混成单声道 → `ReleaseBuffer`，
 * 一次把可用包取空；随后在 `QWaitCondition` 上定时等待 `kPollIntervalMs`。
 * 共享模式的引擎周期一般是 10 ms，5 ms 轮询既能及时取走数据，开销也可以忽略。
 * 注意 `IAudioClient::Start()` 必须调用——loopback 客户端不调它，引擎一个包都不会投递。
 *
 * 设备变化：`IMMNotificationClient` 的回调来自系统线程，只在里面置一个原子标志，
 * 真正的关闭/重开在采集线程下一轮轮询里完成。设备打开失败时按 `kRetryIntervalMs` 重试，
 * 因此拔掉耳机再插回来不需要上层介入。
 *
 * @note
 * - 混音格式只支持 float32 / int16 / int32；其它格式 `openDevice()` 直接失败并记警告，
 *   免得把错位的数据当成音频喂给频谱。
 * - `GetMixFormat` 返回的 `WAVEFORMATEX` 由 COM 分配，用完立刻 `CoTaskMemFree`（见守卫对象），
 *   不留在成员里。
 *
 * @warning 回调在采集线程执行，绝不能在里面直接碰 QWidget / QPixmap，也不要抛异常；
 *          `ReleaseBuffer` 由作用域守卫保证执行，回调抛异常也不会把缓冲区锁死。
 */
#include <QAtomicInt>
#include <QDeadlineTimer>
#include <QList>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QString>
#include <QThread>
#include <QWaitCondition>
#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

#include "win/audio/AudioLoopbackWorker.hpp"
#include "win/common/ComApartment.hpp"
#include "win/common/Win32ErrorText.hpp"

// clang-format off
// windows.h 必须先于 mmreg.h / audioclient.h / avrt.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmreg.h>
#include <avrt.h>
// clang-format on

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcAudioWorker, "mydock.win.audio")

namespace
{
/// 采集线程轮询间隔（毫秒）：共享模式引擎周期一般 10 ms，5 ms 足够及时且开销可忽略。
constexpr qint32 kPollIntervalMs = 5;
/// waitForInit() 等待初始化结果的上限（毫秒）：loopback 初始化不打开硬件，正常几毫秒完成。
constexpr qint32 kInitTimeoutMs = 2000;
/// 设备不可用时的重试间隔（毫秒）：设备插回来后靠它自动恢复。
constexpr qint32 kRetryIntervalMs = 1000;
/// 请求的 loopback 缓冲区时长（100ns）：20 ms，兼顾延迟与丢帧。
constexpr REFERENCE_TIME kBufferDuration = 20LL * 10000;
/// `WAVEFORMATEXTENSIBLE` 的 cbSize 下限（22 字节扩展部分）。
constexpr quint16 kExtensibleFormatSize = 22;
/// IEEE float 与 PCM 在 `WAVEFORMATEXTENSIBLE::SubFormat` 里的 Data1 取值。
constexpr quint32 kSubFormatPcm = 1;
constexpr quint32 kSubFormatIeeeFloat = 3;

/**
 * @brief 缓冲区归还守卫：`ReleaseBuffer` 必须在任何退出路径上执行。
 *
 * @note 上层回调抛异常时析构函数仍然会被调用（栈展开），因此采集客户端不会因为
 *       一次异常就永远拒绝新数据。
 */
class BufferReleaser
{
public:
    /**
     * @brief 记录要归还的缓冲区。
     * @param capture 采集客户端，可为空。
     * @param frameCount `GetBuffer` 返回的帧数，必须原样传回。
     */
    BufferReleaser(IAudioCaptureClient* capture, UINT32 frameCount)
        : m_capture(capture), m_frameCount(frameCount)
    {
    }

    /**
     * @brief 析构时归还缓冲区。
     */
    ~BufferReleaser()
    {
        if (m_capture != nullptr)
        {
            m_capture->ReleaseBuffer(m_frameCount);
        }
    }

    Q_DISABLE_COPY(BufferReleaser)

private:
    IAudioCaptureClient* m_capture;  ///< 采集客户端
    UINT32 m_frameCount;             ///< 本次要归还的帧数
};

/**
 * @brief COM 分配的混音格式归还守卫。
 */
class MixFormatReleaser
{
public:
    /**
     * @brief 记录要释放的格式结构。
     * @param format `GetMixFormat` 返回的指针，可为空。
     */
    explicit MixFormatReleaser(WAVEFORMATEX* format) : m_format(format)
    {
    }

    /**
     * @brief 析构时用 CoTaskMemFree 归还。
     */
    ~MixFormatReleaser()
    {
        if (m_format != nullptr)
        {
            CoTaskMemFree(m_format);
        }
    }

    Q_DISABLE_COPY(MixFormatReleaser)

private:
    WAVEFORMATEX* m_format;  ///< COM 分配的格式结构
};

/**
 * @brief 判断混音格式是否受支持，并给出采样格式。
 * @param format `GetMixFormat` 返回的格式。
 * @param sampleFormat 受支持时写入采样格式。
 * @return 受支持返回 true；未知标签或位深返回 false。
 */
bool detectSampleFormat(const WAVEFORMATEX& format, AudioSampleFormat& sampleFormat)
{
    quint32 tag = format.wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE)
    {
        // 可扩展格式把真实格式放在 SubFormat 的前 4 字节：1 = PCM，3 = IEEE float
        if (format.cbSize < kExtensibleFormatSize)
        {
            return false;
        }
        const auto* extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(&format);
        tag = extensible->SubFormat.Data1;
    }

    if (tag == kSubFormatIeeeFloat && format.wBitsPerSample == 32)
    {
        sampleFormat = AudioSampleFormat::Float32;
        return true;
    }
    if (tag == kSubFormatPcm && format.wBitsPerSample == 16)
    {
        sampleFormat = AudioSampleFormat::Int16;
        return true;
    }
    if (tag == kSubFormatPcm && format.wBitsPerSample == 32)
    {
        sampleFormat = AudioSampleFormat::Int32;
        return true;
    }
    return false;
}

}  // namespace

AudioLoopbackWorker::AudioLoopbackWorker(AudioFrameCallback callback)
    : m_callback(std::move(callback)),
      m_guard(std::make_shared<AudioCallbackGuard>()),
      m_reopenRequested(std::make_shared<QAtomicInt>(0)),
      m_watcher(m_reopenRequested)
{
}

AudioLoopbackWorker::~AudioLoopbackWorker() = default;

void AudioLoopbackWorker::run()
{
    // 采集线程自建 MTA 公寓：Qt 主线程通常已按 STA 初始化 COM，而 COM 对象有公寓亲和性，
    // 不能在主线程创建后拿到本线程直接使用
    // RPC_E_CHANGED_MODE 也按失败处理：采集线程必须是 MTA
    const ComApartment apartment(ComApartment::Model::MultiThreaded);
    if (!apartment.initialized())
    {
        // 记下 HRESULT：RPC_E_CHANGED_MODE（别的组件已把这个线程按 STA 初始化）与
        // E_OUTOFMEMORY 之类的失败要能区分，用户可见文本保持通用
        qCWarning(lcAudioWorker).noquote()
            << "音频采集线程 COM 初始化失败：" << hresultHex(apartment.result());
        setInitResult(false, QStringLiteral("音频采集线程 COM 初始化失败"));
        return;
    }

    // MMCSS「Pro Audio」：把采集线程提到接近实时优先级，系统繁忙时不容易丢帧；
    // 拿不到就按普通优先级跑，不影响功能
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);

    startCapture();

    if (mmcss != nullptr)
    {
        AvRevertMmThreadCharacteristics(mmcss);
    }
    // apartment 析构时 CoUninitialize，顺序在恢复线程优先级之后
}

void AudioLoopbackWorker::startCapture()
{
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(m_enumerator.GetAddressOf()))))
    {
        setInitResult(false, QStringLiteral("音频设备枚举器创建失败"));
        return;
    }

    // 只监听「默认 console 渲染设备变化」：麦克风插拔不触发重开，见 AudioDeviceWatcher
    m_watcher.attach(m_enumerator.Get());

    QString error;
    const bool opened = openDevice(&error);
    setInitResult(opened, error);
    if (opened)
    {
        captureLoop();
    }

    // 采集线程内释放全部 COM 对象：跨公寓 Release 依赖对象本身是自由线程的，
    // 在自己的公寓里清理最稳妥。成功与失败走同一条路径，避免漏注销通知回调。
    closeDevice();
    m_watcher.detach();
    m_enumerator.Reset();
}

void AudioLoopbackWorker::captureLoop()
{
    while (m_stopRequested.loadRelaxed() == 0)
    {
        if (m_capture.Get() == nullptr)
        {
            // 设备丢失后重试：成功就继续采集，失败等下一个重试周期
            QString error;
            if (!openDevice(&error))
            {
                // 同一错误只记一次：没有播放设备时重试是常态，1 秒一条会刷屏
                if (m_lastOpenError != error)
                {
                    m_lastOpenError = error;
                    qCWarning(lcAudioWorker).noquote() << "打开音频设备失败，稍后重试：" << error;
                }
                waitFor(kRetryIntervalMs);
                continue;
            }
            qCInfo(lcAudioWorker).noquote() << "开始采集音频：" << deviceId();
            m_lastOpenError.clear();
        }

        // 设备集合变化（默认设备切换、插拔）：关掉旧客户端，下一轮按新设备重开
        // fetchAndStoreAcquire 是「取走」语义：若在 load 与 store 之间又来了新的置位，
        // load + store 会把它覆盖掉（丢一次设备切换），取走语义不会
        if (m_reopenRequested->fetchAndStoreAcquire(0) != 0)
        {
            closeDevice();
            continue;
        }

        deliverPackets();
        waitFor(kPollIntervalMs);
    }
}

bool AudioLoopbackWorker::openDevice(QString* error)
{
    closeDevice();
    if (m_enumerator.Get() == nullptr)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("音频设备枚举器不可用");
        }
        return false;
    }

    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(m_enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf())))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("没有可用的音频输出设备");
        }
        return false;
    }

    Microsoft::WRL::ComPtr<IAudioClient> client;
    // `IMMDevice::Activate` 把接口 IID 与出参分成两个参数，套不进 IID_PPV_ARGS 宏
    // （宏会展开成「IID + void**」两个实参，参数个数就对不上），所以 IID 显式传
    // `__uuidof(IAudioClient)`，出参走 IID_PPV_ARGS_Helper：它做的是
    // 「static_cast<IUnknown*>(*pp) 派生检查 + reinterpret_cast<void**>」，
    // 与宏里那半边完全一致，因此既保留类型校验也去掉了裸 reinterpret_cast
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                IID_PPV_ARGS_Helper(client.GetAddressOf()))))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("音频客户端激活失败");
        }
        return false;
    }

    WAVEFORMATEX* mixFormat = nullptr;
    if (FAILED(client->GetMixFormat(&mixFormat)) || mixFormat == nullptr)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("读取音频混音格式失败");
        }
        return false;
    }
    // 格式只需要活到 Initialize；用守卫对象保证任何提前返回都不漏
    const MixFormatReleaser formatGuard(mixFormat);

    AudioSampleFormat sampleFormat = AudioSampleFormat::Float32;
    if (!detectSampleFormat(*mixFormat, sampleFormat))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("不支持的音频混音格式（位深 %1，声道 %2）")
                         .arg(mixFormat->wBitsPerSample)
                         .arg(mixFormat->nChannels);
        }
        return false;
    }

    // 共享模式 loopback：hnsBufferDuration 交给引擎决定实际周期，20 ms 是常见取值
    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                  kBufferDuration, 0, mixFormat, nullptr)))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("音频回环客户端初始化失败");
        }
        return false;
    }

    Microsoft::WRL::ComPtr<IAudioCaptureClient> capture;
    if (FAILED(client->GetService(IID_PPV_ARGS(capture.GetAddressOf()))))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("取音频采集接口失败");
        }
        return false;
    }

    // 必须显式 Start()：loopback 客户端不调用它，引擎不会把任何音频包投递过来
    // （Initialize 只是准备好流，Start 才让它开始跑）
    if (FAILED(client->Start()))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("音频回环流启动失败");
        }
        return false;
    }

    // 设备 id 只用于日志：取不到不影响采集。局部变量不叫 deviceId，避免与 getter 同名
    LPWSTR idText = nullptr;
    QString endpointId;
    if (SUCCEEDED(device->GetId(&idText)) && idText != nullptr)
    {
        endpointId = QString::fromWCharArray(idText);
        CoTaskMemFree(idText);
    }

    m_sampleFormat = sampleFormat;
    m_device = device;
    m_client = client;
    m_capture = capture;
    {
        QMutexLocker locker(&m_mutex);
        m_deviceId = endpointId;
        m_sampleRate = static_cast<qreal>(mixFormat->nSamplesPerSec);
        m_channelCount = static_cast<qint32>(mixFormat->nChannels);
    }
    return true;
}

void AudioLoopbackWorker::closeDevice()
{
    if (m_client.Get() != nullptr)
    {
        // 先停流再释放：Stop 是幂等的，但漏掉它会留下一个还在跑的音频流
        m_client->Stop();
    }
    m_capture.Reset();
    m_client.Reset();
    m_device.Reset();

    QMutexLocker locker(&m_mutex);
    m_deviceId.clear();
    m_sampleRate = 0.0;
    m_channelCount = 0;
}

void AudioLoopbackWorker::deliverPackets()
{
    if (m_capture.Get() == nullptr)
    {
        return;
    }

    for (;;)
    {
        UINT32 packetFrames = 0;
        HRESULT result = m_capture->GetNextPacketSize(&packetFrames);
        if (FAILED(result))
        {
            break;
        }
        if (packetFrames == 0)
        {
            return;
        }

        BYTE* data = nullptr;
        UINT32 frameCount = 0;
        DWORD flags = 0;
        result = m_capture->GetBuffer(&data, &frameCount, &flags, nullptr, nullptr);
        if (FAILED(result))
        {
            break;
        }

        // 归还守卫先就位：即使上层回调抛异常，缓冲区也不会一直不还
        const BufferReleaser releaser(m_capture.Get(), frameCount);
        if (frameCount > 0 && data != nullptr)
        {
            deliverFrames(data, frameCount, flags);
        }
    }

    // 采集接口出错：设备被移除或音频服务重启，交给主循环重开
    qCWarning(lcAudioWorker) << "音频采集接口返回错误，准备重新打开设备";
    m_reopenRequested->storeRelaxed(1);
}

void AudioLoopbackWorker::deliverFrames(const BYTE* data, quint32 frameCount, DWORD flags)
{
    const qsizetype count = static_cast<qsizetype>(frameCount);

    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0)
    {
        // 静音标记表示数据区内容未定义，必须自己填 0，不能直接送出去
        m_mono.resize(count);
        std::fill(m_mono.begin(), m_mono.end(), 0.0F);
    }
    else
    {
        const quint32 channels = m_channelCount > 0 ? static_cast<quint32>(m_channelCount) : 1;
        mixToMono(data, frameCount, channels, m_sampleFormat, &m_mono);
    }

    // 用守卫而不是「看一眼标志」：开始回调与关掉使能之间有竞态，
    // 守卫把「在途计数」也管上，stop() 才能等在途回调真正退出
    if (m_callback && m_guard->tryBegin())
    {
        try
        {
            m_callback(m_mono.constData(), count);
        }
        catch (...)
        {
            // 回调抛异常属于调用方违约：吞掉并记一条警告，绝不让它穿出线程导致 terminate。
            // 只记第一次：每帧一条会在 30 fps 下刷屏；抛过异常后采集仍会继续回调，
            // 但调用方自己持有的状态已经不可信，这条警告就是「后续数据可能不对」的信号
            if (!m_callbackThrew)
            {
                m_callbackThrew = true;
                qCWarning(lcAudioWorker) << "音频帧回调抛出异常，已忽略本次回调"
                                            "（后续仍会继续回调，但调用方状态无保证）";
            }
        }
        m_guard->end();
    }
}

void AudioLoopbackWorker::setInitResult(bool succeeded, const QString& error)
{
    QMutexLocker locker(&m_mutex);
    m_initSucceeded = succeeded;
    m_initError = error;
    m_initFinished = true;
    m_initDone.wakeAll();
}

void AudioLoopbackWorker::waitFor(qint32 intervalMs)
{
    QMutexLocker locker(&m_mutex);
    if (m_stopRequested.loadRelaxed() != 0)
    {
        return;
    }
    // 用同一个绝对 deadline 循环等待：QWaitCondition 可能虚假唤醒，不能一次就返回
    QDeadlineTimer deadline(intervalMs);
    while (m_stopRequested.loadRelaxed() == 0 && !deadline.hasExpired())
    {
        m_wake.wait(&m_mutex, deadline);
    }
}

bool AudioLoopbackWorker::waitForInit(QString* error)
{
    QMutexLocker locker(&m_mutex);
    QDeadlineTimer deadline(kInitTimeoutMs);
    while (!m_initFinished && !deadline.hasExpired())
    {
        m_initDone.wait(&m_mutex, deadline);
    }

    if (!m_initFinished)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("音频采集初始化超时");
        }
        return false;
    }
    if (!m_initSucceeded && error != nullptr)
    {
        *error = m_initError;
    }
    return m_initSucceeded;
}

std::shared_ptr<AudioCallbackGuard> AudioLoopbackWorker::callbackGuard() const
{
    return m_guard;
}

void AudioLoopbackWorker::requestStop()
{
    // 顺序很重要：先关回调使能，此后即使线程还在跑也不会再开始新的回调；
    // 调用方随后用 callbackGuard()->waitForIdle() 等在途回调退出
    m_guard->disable();
    m_stopRequested.storeRelaxed(1);
    // 立刻唤醒可能正在等待轮询间隔的采集循环，不必等它自然醒来
    QMutexLocker locker(&m_mutex);
    m_wake.wakeAll();
}

QString AudioLoopbackWorker::deviceId() const
{
    QMutexLocker locker(&m_mutex);
    return m_deviceId;
}

qreal AudioLoopbackWorker::sampleRate() const
{
    QMutexLocker locker(&m_mutex);
    return m_sampleRate;
}

qint32 AudioLoopbackWorker::channelCount() const
{
    QMutexLocker locker(&m_mutex);
    return m_channelCount;
}
}  // namespace my_dock::win
