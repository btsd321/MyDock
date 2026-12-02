/**
 * @file   AudioLoopback.hpp
 * @brief  WASAPI 回环采集：把系统正在播放的声音变成单声道 float 帧回调。
 *
 * @details
 * `spectrum` 小部件的数据来源（契约 [docs/widget-host.md] §7）：
 * - 用 WASAPI 共享模式 + `AUDCLNT_STREAMFLAGS_LOOPBACK` 采集**默认渲染设备**的输出；
 * - 采集在独立线程里轮询 `IAudioCaptureClient`，多声道按前两声道求均值混成单声道；
 * - 注册 `IMMNotificationClient`，默认设备切换后自动关掉旧客户端并按新设备重开；
 * - 没有可用设备、混音格式不受支持时 `start()` 返回 false 并记警告，不崩溃、不阻塞等设备。
 *
 * 本文件只放公开 API；采集线程、WASAPI 客户端与设备通知在
 * [AudioLoopbackWorker.hpp](AudioLoopbackWorker.hpp) 里，两者加起来才是一个完整实现。
 *
 * @note
 * - `start()` 会等采集线程报告初始化结果，最多阻塞 `kInitTimeoutMs`（2 秒），
 *   正常情况几毫秒内返回；`stop()` 会等待采集线程退出，最多 3 秒，可重复调用。
 * - 回调在**采集线程**执行，不是 GUI 线程。
 * - 设备消失后内部按 1 秒间隔重试，设备插回来会自动恢复，上层只看到数据流中断。
 * - 线程模型：采集线程自己 `CoInitializeEx(COINIT_MULTITHREADED)`，
 *   不在 Qt 主线程（通常是 STA）创建任何 WASAPI 对象。
 *
 * @warning 回调里不得直接操作 QWidget / QPixmap，也不要抛异常：
 *          必须用 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 或队列信号切回 GUI 线程，
 *          且回调内的耗时操作会直接导致丢帧。
 */
#pragma once

#include <QList>
#include <QString>
#include <QtGlobal>
#include <functional>
#include <memory>

namespace my_dock::win
{
/**
 * @brief 内部实现类（采集线程），定义见 AudioLoopbackWorker.hpp，不属于对外接口。
 */
class AudioLoopbackWorker;

/**
 * @brief 音频帧回调：`samples` 为单声道 float 采样，`count` 为采样点个数。
 *
 * @note 指针只在回调期间有效，需要留存请自行拷贝。
 */
using AudioFrameCallback = std::function<void(const float* samples, qsizetype count)>;

/**
 * @brief WASAPI 混音采样格式：只覆盖共享模式最常见的三种。
 */
enum class AudioSampleFormat : qint32
{
    Float32 = 0,  ///< 32 位 IEEE 浮点（Windows 默认混音格式）
    Int16 = 1,    ///< 16 位有符号 PCM
    Int32 = 2     ///< 32 位有符号 PCM
};

/**
 * @brief 把交织多声道数据混成单声道 float。
 * @param data 原始数据指针；空指针时输出全 0。
 * @param frameCount 帧数（每帧含 `channels` 个采样）。
 * @param channels 声道数；小于 1 时按单声道处理，大于 2 时只取前两声道。
 * @param format 采样格式。
 * @param output 输出缓冲区，函数内部会 resize 到 `frameCount`。
 * @note 多声道只取前两声道均值：中置与环绕声道电平差异大，全部平均会把主音量压得过低。
 *       导出成独立函数是为了让这段换算可以脱离音频设备直接单测。
 */
void mixToMono(const quint8* data, quint32 frameCount, quint32 channels, AudioSampleFormat format,
               QList<float>* output);

/**
 * @brief 由混音格式的关键字段判定受支持的采样格式。
 * @param formatTag `WAVEFORMATEX::wFormatTag`（可扩展格式为 `WAVE_FORMAT_EXTENSIBLE`）。
 * @param bitsPerSample 位深。
 * @param subFormatTag 可扩展格式 `SubFormat` 的 Data1（PCM=1、IEEE float=3）；非可扩展格式忽略。
 * @param sampleFormat 受支持时写入采样格式。
 * @return 受支持返回 true；未知标签 / 位深组合返回 false。
 * @note 采集（回环）与渲染（输出）共用这一份判定：两处各写一遍最容易出现「采集认 32 位、
 *       渲染不认」这种只在某台机器上暴露的偏差。纯逻辑，可脱离音频设备单测。
 */
bool sampleFormatFromMixFormat(quint32 formatTag, quint16 bitsPerSample, quint32 subFormatTag,
                               AudioSampleFormat* sampleFormat);

/**
 * @brief `start()` 的失败原因。
 *
 * @details
 * 调用方最常混淆的是前两种：「已在运行」表示采集正常、换回调要先 `stop()`；
 * 「设备正在重开」表示采集线程还活着、只是设备暂时不在（`isActive()` 此刻为 false），
 * 这时**不要**按 `!isActive()` 反复重试 `start()`，等它自动恢复即可。
 */
enum class AudioStartError : qint32
{
    None = 0,                ///< 成功
    AlreadyRunning = 1,      ///< 已在运行且设备正常：更换回调需要先 stop()
    DeviceReopening = 2,     ///< 采集在运行但设备正在重开：等待自动恢复，不要重复 start()
    NoCallback = 3,          ///< 回调为空
    NoDeviceOrInit = 4,      ///< 没有可用设备 / COM 初始化失败 / 混音格式不受支持
    PreviousThreadStuck = 5  ///< 上一次采集线程仍未退出（极罕见），不能再开新会话
};

/**
 * @brief WASAPI 回环采集器：默认输出设备的系统混音。
 */
class AudioLoopback
{
public:
    /**
     * @brief 构造未启动的采集器，不做任何系统调用。
     */
    AudioLoopback();

    /**
     * @brief 析构时停止采集并释放 COM 对象。
     */
    ~AudioLoopback();

    Q_DISABLE_COPY(AudioLoopback)

    /**
     * @brief 启动采集。
     * @param callback 音频帧回调，在采集线程执行；传空函数对象返回 false。
     * @param error 可选错误输出，启动失败时写入中文原因。
     * @param errorCode 可选失败原因枚举，调用方据此决定要不要重试。
     * @return 启动成功返回 true；失败返回 false，原因见 `error` / `errorCode`。
     * @note - 已在运行时返回 `AlreadyRunning`，不再静默丢弃新回调；更换回调请先 `stop()`。
     *       - 采集还在跑但设备正在重开时返回 `DeviceReopening`（此时 `isActive()` 为 false）：
     *         调用方应当等待自动恢复，**不要**按 `!isActive()` 反复重试 `start()`。
     *       - 上一次走到 join 超时的线程还没退出时返回 `PreviousThreadStuck`。
     */
    bool start(AudioFrameCallback callback, QString* error = nullptr,
               AudioStartError* errorCode = nullptr);

    /**
     * @brief 停止采集并释放设备与线程。
     * @note 可重复调用；返回后不会再收到任何回调。实现上先关回调使能、再等在途回调退出
     *       （最多 1 秒）、最后等线程结束（最多 3 秒）；若线程仍未退出，它会被挂到
     *       进程级的待回收列表，在下一次 `start()` / `stop()` / 析构时释放——
     *       既不会析构运行中的 QThread，也不会永久泄漏。
     */
    void stop();

    /**
     * @brief 是否正在采集。
     * @return 采集线程存活**且**设备已打开返回 true；重开设备的瞬间可能短暂为 false。
     * @note 小部件用它决定是否显示采集状态；`false` 时频谱应显示空态而不是最后一帧。
     */
    bool isActive() const;

    /**
     * @brief 当前采集设备的端点 id。
     * @return 设备 id 字符串；未启动或设备打开失败时为空串。
     * @note 只用于日志与调试，格式由系统决定。
     */
    QString deviceId() const;

    /**
     * @brief 当前设备的混音采样率。
     * @return 采样率（Hz）；未启动时为 0。
     * @note `SpectrumAnalyzer` 的频段换算依赖它，设备切换后可能变化，建议周期性复查。
     */
    qreal sampleRate() const;

    /**
     * @brief 当前设备的声道数。
     * @return 声道数；未启动时为 0。
     */
    qint32 channelCount() const;

private:
    /**
     * @brief 停止并回收一个采集线程。
     * @param worker 目标线程，可为空。
     * @note 先关回调使能、再等在途回调退出、最后等线程结束；线程超时未退出时把它挂到
     *       进程级待回收列表（见 AudioLoopback.cpp 的 `parkWorkerForReclaim`），
     *       由后续的 `start()` / `stop()` / 析构回收。
     */
    void shutdownWorker(const std::shared_ptr<AudioLoopbackWorker>& worker);

    std::shared_ptr<AudioLoopbackWorker> m_worker;  ///< 采集线程；未启动时为空
};
}  // namespace my_dock::win
