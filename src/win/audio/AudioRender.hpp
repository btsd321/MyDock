/**
 * @file   AudioRender.hpp
 * @brief  WASAPI 共享模式音频渲染：把交织 float 采样推到默认输出设备。
 *
 * @details
 * 壁纸辅助进程（`my_dock_wallpaper.exe`）用它在启动台播放壁纸音轨。与 `AudioLoopback`
 * （采集）相反，这里做**输出**：
 * - 打开默认渲染设备（eRender / eConsole），用设备自己的混音格式（`IAudioClient::GetMixFormat`）；
 * - `AUDCLNT_STREAMFLAGS_EVENTCALLBACK` + `QThread` 里的 `WaitForMultipleObjects`（数据事件与
 *   唤醒事件）：系统要数据时才填，不做定时轮询，也不会在调用方线程上阻塞；
 * - 写入时按设备格式（float32 / int16 / int32）与音量把 float 采样转换后交给
 *   `IAudioRenderClient`；缓冲欠载时补静音，绝不阻塞调用方；
 * - 设备切换 / 拔出由调用方（`wallpaperhost::AudioChannel`）发现后 `stop()` 再 `start()`：
 *   本类在读写设备失败码里识别 `AUDCLNT_E_DEVICE_INVALIDATED` 并主动结束音频线程。
 *
 * @note
 * - `start()` / `stop()` 由类内的互斥量串行化，可在多线程调用；`setVolume()` /
 *   `pushSamples()` / 各个查询接口都可以在任意线程调用。
 * - `start()` 会等音频线程报告初始化结果，最多阻塞 `kAudioRenderInitTimeoutMs`；失败路径上
 *   还会再等一次线程退出（最多 `kAudioRenderStopTimeoutMs`）。
 * - `stop()` 等待音频线程退出的上限是 `kAudioRenderStopTimeoutMs`。超时说明线程卡在驱动调用里：
 *   此时**放弃**这份实现（置为 `abandoned`，状态不清空、不再复用），下一次 `start()` 会换一份
 *   全新的实现，卡住的线程随它持有的共享状态一起自然结束——这样既不会 UAF，也不会让
 *   `my_dock_wallpaper.exe` 关不掉。
 * - 没有可用设备、混音格式不受支持、COM 初始化失败：`start()` 返回 false 并写 error，
 *   不抛异常、不阻塞等设备——壁纸应当照常出帧。
 * - 音频线程自己 `CoInitializeEx(COINIT_MULTITHREADED)`；本类不要求调用线程先做 COM 初始化。
 * - 音量在采样域相乘，**不写** `ISimpleAudioVolume`：用户仍可在系统混音器里单独调本进程。
 */

#pragma once

#include <QMutex>
#include <QString>
#include <QtGlobal>
#include <memory>

namespace my_dock::win
{
/**
 * @brief 音频线程初始化结果的上限等待时间（毫秒）。
 * @note 正常几毫秒内就绪；没有设备时通常也是立刻失败。
 */
inline constexpr qint32 kAudioRenderInitTimeoutMs = 2000;

/**
 * @brief 等待音频线程退出的上限（毫秒）。
 * @note 超过它只告警：极少数驱动会卡在 `Initialize` / `Start` 里，此时宁可放弃等待，
 *       也不让 `my_dock_wallpaper.exe` 关不掉。
 */
inline constexpr qint32 kAudioRenderStopTimeoutMs = 3000;

/**
 * @brief 待播缓冲的上限（毫秒）：超出后丢弃最旧的数据，避免延迟越攒越大。
 */
inline constexpr qint32 kAudioRenderBufferMs = 1000;

/**
 * @brief WASAPI 共享模式音频渲染器（输出默认设备）。
 */
class AudioRender final
{
public:
    /**
     * @brief 构造；不做任何系统调用。
     */
    AudioRender();

    /**
     * @brief 析构：停止并释放设备。
     */
    ~AudioRender();

    Q_DISABLE_COPY(AudioRender)

    /**
     * @brief 打开默认渲染设备并启动播放。
     * @param error 失败时写入可读原因，可为 nullptr。
     * @return 成功返回 true；没有设备 / 初始化失败 / 已在运行返回 false。
     * @note 已在运行时不重复打开：调用方应先 `stop()` 再 `start()`。
     */
    bool start(QString* error = nullptr);

    /**
     * @brief 停止播放并等待音频线程退出。
     * @note 可重复调用。线程正常退出时设备信息与待播缓冲一并清空；超时则放弃这份实现
     *       （见类说明），返回时卡住的线程可能仍在跑，但它持有的是另一份共享状态。
     */
    void stop();

    /**
     * @brief 是否打开且正在播放。
     * @return 音频线程存活且流已启动返回 true。
     */
    bool isActive() const;

    /**
     * @brief 当前设备的混音采样率。
     * @return 采样率（Hz）；未启动或已停止时为 0。
     */
    qint32 sampleRate() const;

    /**
     * @brief 当前设备的混音声道数。
     * @return 声道数；未启动或已停止时为 0。
     */
    qint32 channelCount() const;

    /**
     * @brief 设置音量。
     * @param volume 0..1（越界夹取）；0 表示静音但仍占用设备。
     * @note 只在写入时相乘，不改变系统混音器里本进程的音量。
     */
    void setVolume(qreal volume);

    /**
     * @brief 推入一段交织 float 采样（声道数与 `channelCount()` 对齐）。
     * @param samples 采样指针；空或 `frames` 非正时为空操作。
     * @param frames 帧数（每帧含 `channelCount()` 个采样）。
     * @note 缓冲满时丢弃最旧的数据并计数（见 `droppedFrames()`）；未启动时整段丢弃。
     */
    void pushSamples(const float* samples, qint32 frames);

    /**
     * @brief 累计因缓冲不足被丢掉的帧数。
     * @return 帧数；只用于诊断与用例。
     */
    qint64 droppedFrames() const;

    /**
     * @brief 累计因缓冲欠载而补静音的帧数。
     * @return 帧数；只用于诊断与用例。
     */
    qint64 underrunFrames() const;

    /**
     * @brief 待播缓冲里现有的帧数（近似值）。
     * @return 帧数；未启动或已停止时为 0。
     */
    qint32 queuedFrames() const;

    /**
     * @brief 当前设备的端点 id。
     * @return 设备 id 字符串；未启动或已停止时为空。
     */
    QString deviceId() const;

private:
    struct Impl;

    /**
     * @brief 换一份全新的实现（卡住的线程仍然持有旧实现，由它自己释放）。
     * @note 调用方必须持有 `m_mutex`。
     */
    void replaceImpl();

    mutable QMutex m_mutex;        ///< 串行化 start() / stop() 与实现指针替换
    std::shared_ptr<Impl> m_impl;  ///< 音频线程、设备与缓冲
};
}  // namespace my_dock::win
