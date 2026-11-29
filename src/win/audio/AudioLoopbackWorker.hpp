/**
 * @file   AudioLoopbackWorker.hpp
 * @brief  AudioLoopback 的内部采集线程：WASAPI 客户端、设备变化通知与重开逻辑。
 *
 * @details
 * 本文件是 `AudioLoopback` 的实现细节，不属于公开接口：只有
 * `AudioLoopback.cpp`（创建/回收）与 `AudioLoopbackWorker.cpp`（实现）包含它。
 * 拆出来的原因是把「WASAPI 与 COM 的脏活」集中在一个文件里，公开 API 那侧只留状态机。
 *
 * 线程模型：`AudioLoopback::start()` 拉起这个 `QThread`，所有 WASAPI 对象都在
 * `run()` 所属线程内创建、使用、释放；采集线程自己以 MTA 模型初始化 COM，
 * 因此与 Qt 主线程（通常是 STA）互不影响。主线程只通过互斥量读设备信息、
 * 用条件变量唤醒/等待采集线程。
 *
 * @note 头文件里出现 Win32 / COM 类型是刻意的：本文件位于 `src/win/`，
 *       这些类型不会外泄到 `src/widgets` 或 `src/ui`（公开头 AudioLoopback.hpp 只有 Qt 类型）。
 *
 * @warning 这个类的成员只能由 `AudioLoopback` 或采集线程自己访问；
 *          除 `waitForInit` / `requestStop` / 三个设备信息 getter 外都不是线程安全的。
 */
#pragma once

#include <QAtomicInt>
#include <QList>
#include <QMutex>
#include <QString>
#include <QThread>
#include <QWaitCondition>
#include <memory>

#include "win/audio/AudioCallbackGuard.hpp"
#include "win/audio/AudioDeviceWatcher.hpp"
#include "win/audio/AudioLoopback.hpp"

// clang-format off
// windows.h 必须先于 mmdeviceapi.h / audioclient.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>
// clang-format on

namespace my_dock::win
{
/**
 * @brief 采集线程：初始化 WASAPI 客户端并在循环里取帧回调。
 *
 * @note 只由 `AudioLoopback` 创建与回收。
 */
class AudioLoopbackWorker : public QThread
{
public:
    /**
     * @brief 构造采集线程（不启动）。
     * @param callback 音频帧回调，由本对象持有。
     */
    explicit AudioLoopbackWorker(AudioFrameCallback callback);

    /**
     * @brief 析构：调用方必须已确认线程结束。
     */
    ~AudioLoopbackWorker() override;

    Q_DISABLE_COPY(AudioLoopbackWorker)

    /**
     * @brief 等待采集线程报告初始化结果。
     * @param error 可选错误输出。
     * @return 初始化成功返回 true；失败或超时返回 false。
     */
    bool waitForInit(QString* error);

    /**
     * @brief 请求停止：先关回调使能，再置停止标志并唤醒采集循环。
     * @note 第一步就把「是否还能回调上层」关掉，因此即使后续线程没能及时退出、
     *       甚至线程对象被放弃回收，也不会再回调到上层可能已经销毁的对象。
     *       调用方随后应调用 `callbackGuard()->waitForIdle()` 确认在途回调也退出了。
     */
    void requestStop();

    /**
     * @brief 取回调守卫。
     * @return 守卫的共享引用；`AudioLoopback` 在等线程退出前后用它确认没有在途回调。
     */
    std::shared_ptr<AudioCallbackGuard> callbackGuard() const;

    /**
     * @brief 当前采集设备 id。
     * @return 设备端点 id；未打开时为空串。
     */
    QString deviceId() const;

    /**
     * @brief 当前设备混音采样率。
     * @return 采样率（Hz）；未打开时为 0。
     */
    qreal sampleRate() const;

    /**
     * @brief 当前设备声道数。
     * @return 声道数；未打开时为 0。
     */
    qint32 channelCount() const;

protected:
    /**
     * @brief 线程入口：初始化 COM、打开设备、进入采集循环、退出前释放全部 COM 对象。
     */
    void run() override;

private:
    /**
     * @brief 建立枚举器与设备变化通知，打开设备并进入采集循环。
     */
    void startCapture();

    /**
     * @brief 采集主循环：取帧、定时等待、按需重开设备。
     */
    void captureLoop();

    /**
     * @brief 按默认渲染设备打开 WASAPI 回环客户端。
     * @param error 可选错误输出。
     * @return 打开成功返回 true；失败时保证没有半开状态。
     */
    bool openDevice(QString* error);

    /**
     * @brief 释放流、客户端与设备信息。
     */
    void closeDevice();

    /**
     * @brief 取走当前可用的全部音频包并回调上层。
     */
    void deliverPackets();

    /**
     * @brief 把一个包混成单声道后回调上层。
     * @param data 原始数据指针。
     * @param frameCount 帧数（每帧含全部声道）。
     * @param flags `GetBuffer` 返回的标志位。
     */
    void deliverFrames(const BYTE* data, quint32 frameCount, DWORD flags);

    /**
     * @brief 报告初始化结果并唤醒 `waitForInit()`。
     * @param succeeded 是否成功。
     * @param error 失败原因。
     */
    void setInitResult(bool succeeded, const QString& error);

    /**
     * @brief 在唤醒条件上等待指定时长，可被 `requestStop()` 提前打断。
     * @param intervalMs 等待毫秒数。
     * @note 用绝对 deadline 循环等待，避免 QWaitCondition 的虚假唤醒提前返回。
     */
    void waitFor(qint32 intervalMs);

    AudioFrameCallback m_callback;                ///< 上层回调，只在采集线程调用
    std::shared_ptr<AudioCallbackGuard> m_guard;  ///< 回调守卫，与 AudioLoopback 共享
    mutable QMutex m_mutex;                       ///< 保护初始化握手、设备信息与条件变量
    QWaitCondition m_initDone;                    ///< 初始化完成时唤醒 start()
    QWaitCondition m_wake;                        ///< 停止或重开设备时唤醒采集循环
    bool m_initFinished{false};                   ///< 是否已报告初始化结果
    bool m_initSucceeded{false};                  ///< 初始化是否成功
    QString m_initError;                          ///< 初始化失败原因
    QAtomicInt m_stopRequested{0};                ///< 停止标志
    /// 设备变化的重开标志：与通知回调共享所有权，通知对象的生命周期长于本线程也不会写已释放内存
    std::shared_ptr<QAtomicInt> m_reopenRequested;
    AudioDeviceWatcher m_watcher;  ///< 默认渲染设备变化监听
    QString m_lastOpenError;       ///< 上次记过的打开设备错误，用于抑制重试刷屏
    bool m_callbackThrew{false};   ///< 回调是否抛过异常（只记一条警告，避免每帧刷屏）
    QString m_deviceId;            ///< 当前设备 id，受 m_mutex 保护
    qreal m_sampleRate{0.0};       ///< 当前采样率，受 m_mutex 保护
    qint32 m_channelCount{0};      ///< 当前声道数，受 m_mutex 保护
    AudioSampleFormat m_sampleFormat{AudioSampleFormat::Float32};  ///< 当前采样格式
    QList<float> m_mono;  ///< 单声道混合缓冲区，复用以避免每包分配
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> m_enumerator;  ///< 设备枚举器
    Microsoft::WRL::ComPtr<IMMDevice> m_device;                ///< 当前设备
    Microsoft::WRL::ComPtr<IAudioClient> m_client;             ///< 音频客户端
    Microsoft::WRL::ComPtr<IAudioCaptureClient> m_capture;     ///< 采集客户端
};
}  // namespace my_dock::win
