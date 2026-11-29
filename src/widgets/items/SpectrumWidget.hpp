/**
 * @file   SpectrumWidget.hpp
 * @brief  频谱小部件：WASAPI 回环采集 + 1024 点 FFT 的柱状频谱，有声音 30 fps。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的 `spectrum`：
 * - 采集层是 `win::AudioLoopback`（子模块 C），回环默认输出设备；
 * - 数学层是 `widgets::SpectrumAnalyzer`（子模块 C）：内部累积一窗 1024 点后才出一次
 *   对数频段幅度；不足一窗时返回上一次结果且不推进平滑；
 * - 频段数来自设置（16–64）；
 * - 有声音时 33 ms 刷新一次（约 30 fps）；**静音 2 秒后停刷**，等新的有声帧到达再恢复。
 *
 * 文件前半部分是**纯函数**（柱状几何、静音判定），不碰 QWidget 与音频设备，
 * 因此可以脱离 GUI 直接单测；后半部分才是窗口类。
 *
 * 线程模型（这是本文件最需要小心的地方）：
 * - `AudioLoopback` 的回调在**采集线程**：它只把单声道采样拷进加锁的环形缓冲并更新帧时间
 *   （都是标量，没有分配），**不碰 QWidget/QPixmap**，也不回投 `Qt::BlockingQueuedConnection`
 *   （宿主 stop 时会阻塞等待，会死锁）；
 * - GUI 线程每 33 ms 取走最新的 ≤1024 点喂 `SpectrumAnalyzer::process()`，
 *   再把柱状几何算好缓存，`paintContent()` 只 `fillRect`；
 * - 静音停刷后由一个 250 ms 的维护定时器负责恢复：它同时承担「每秒复查采样率」
 *   （设备切换后混音采样率会变）与「采集没起来时重试」两件事。
 *
 * @note
 * - 停与恢复**共用同一套判据**：`kSpectrumSilenceLevel` 作用在 FFT 出来的归一化频段幅度上
 *   （0.02 ≈ -34 dBFS）。恢复时维护定时器会把环形缓冲里的新数据过一遍 FFT，
 *   任一频段达到阈值才重新拉起 33 ms 定时器；不再另设「块峰值」阈值，
 *   否则 -40 dBFS 这类素材会陷入「刚停就被峰值唤醒、醒来又判静音」的两秒闪烁。
 * - `WidgetContext` 只提供 `setInterval` / `clearTimer`，没有暂停/恢复语义，
 *   因此「停刷」= 注销 33 ms 定时器并把句柄清零，恢复时重新注册一个同间隔的定时器。
 * - 没有可用设备时 `AudioLoopback::start()` 返回 false：频谱保持空态、不报错，
 *   日志每秒最多一条 debug（`kSpectrumLogIntervalMs`）。
 *
 * @warning 回调捕获了 `this`：析构与 `onDispose()` 都必须先停采集再放掉定时器，
 *          否则可能在窗口销毁后收到回调。`AudioLoopback::stop()` 返回后保证不再回调。
 */

#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QMutex>
#include <QRect>
#include <QString>
#include <QtGlobal>
#include <array>

#include "widgets/host/SpectrumAnalyzer.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "win/audio/AudioLoopback.hpp"

class QPainter;
class QResizeEvent;
class QShowEvent;

namespace my_dock::widgets
{
/// 有声音时的重绘周期（毫秒）：33 ms ≈ 30 fps（契约 §7）。
inline constexpr qint32 kSpectrumFrameIntervalMs = 33;

/// 维护定时器周期（毫秒）：复查采样率、重试采集、静音停刷后的恢复探测。
inline constexpr qint32 kSpectrumMaintenanceIntervalMs = 250;

/// 静音判定窗口（毫秒）：契约 §7 要求「静音 2 秒后停刷」。
inline constexpr qint32 kSpectrumSilenceHoldMs = 2000;

/// 柱间间隙（逻辑像素，契约要求 2 px）。
inline constexpr qint32 kSpectrumBarGapPx = 2;

/// 环形缓冲容量（采样点）：4096 点在 48 kHz 下约 85 ms，远大于一次取帧的 1024 点。
inline constexpr qint32 kSpectrumRingCapacity = 4096;

/**
 * @brief 静音阈值（归一化频段幅度 0..1，满幅正弦 ≈ 1.0）。
 *
 * @note 停刷与恢复都用它，单位与刻度完全一致：
 *       幅度 0.02 ≈ -34 dBFS（`20·log10(0.02)`）。低于它的频段算「没有能量」，
 *       所有频段都低于它、且静音窗口已满，才停刷；恢复时同样是「任一频段达到它」。
 */
inline constexpr qreal kSpectrumSilenceLevel = 0.02;

/// 采集启动失败的重试间隔（毫秒）。
inline constexpr qint32 kSpectrumStartRetryIntervalMs = 1000;

/// 采集失败日志的最小间隔（毫秒）：每秒最多一条 debug。
inline constexpr qint32 kSpectrumLogIntervalMs = 1000;

/// 「还没尝试过启动」的哨兵：让第一次调用不受节流窗口限制。
inline constexpr qint64 kSpectrumStartAttemptUnset = -kSpectrumStartRetryIntervalMs;

/**
 * @brief 计算柱状频谱的几何（纯函数）。
 * @param area 可用绘制区域（窗口坐标）。
 * @param levels 每个频段的幅度 0..1；长度即频段数。
 * @param gapPx 柱间间隙（逻辑像素，实际会按槽宽收缩）。
 * @return 与 `levels` 等长的矩形列表，**底对齐**；高度为 0 的柱返回空矩形（绘制时跳过）。
 *         `levels` 为空、区域没有面积、或区域窄到放不下这么多柱子时返回空列表。
 * @note 槽宽 = 区域宽 / 频段数（整数除法），柱宽 = 槽宽 - 间隙；窗口极窄时
 *       宁可整排不画，也不画成互相重叠的噪点。
 */
QList<QRect> computeSpectrumBars(const QRect& area, const QList<qreal>& levels, qint32 gapPx);

/**
 * @brief 判断所有频段是否都低于静音阈值（纯函数）。
 * @param levels 每个频段的幅度 0..1。
 * @param silenceLevel 静音阈值。
 * @return 全都不低于阈值时返回 false；有空列表时返回 true（没数据视作静音）。
 */
bool isSpectrumSilent(const QList<qreal>& levels, qreal silenceLevel);

/**
 * @brief 判断是否该停掉 33 ms 刷新定时器（纯函数）。
 * @param nowMs 当前时刻（自采集启动以来的毫秒数）。
 * @param lastSoundMs 最后一次「有声音」的时刻。
 * @param lastFrameMs 最后一次收到音频帧的时刻。
 * @param levels 当前频段幅度。
 * @param silenceLevel 静音阈值。
 * @param holdMs 静音窗口（契约 §7 为 2000 ms）。
 * @return 该停刷时返回 true。
 * @note 两个条件满足任一即停：
 *       1. 超过窗口没有收到任何帧（设备被拔掉、音频服务重启）；
 *       2. 所有频段都低于阈值，且超过窗口没有「有声音」的帧。
 *       第 2 条是契约 §7 的「静音 2 秒后停刷」：WASAPI 静音时仍以 0 数据回调，
 *       所以必须同时看幅度，不能只看帧时间。
 */
bool shouldStopSpectrumRefresh(qint64 nowMs, qint64 lastSoundMs, qint64 lastFrameMs,
                               const QList<qreal>& levels, qreal silenceLevel, qint64 holdMs);

/**
 * @brief 频谱小部件窗口。
 */
class SpectrumWidget final : public WidgetWindow
{
    Q_OBJECT

public:
    /**
     * @brief 构造窗口并绑定宿主上下文。
     * @param context 宿主上下文；生命周期必须长于本窗口。
     * @note 构造函数只做成员初始化与上下文绑定：定时器、采集与首次缓存都在
     *       `applySettings()` 里启动。
     */
    explicit SpectrumWidget(WidgetContext* context);

    ~SpectrumWidget() override;

    /**
     * @brief 创建函数，供 `WidgetRegistrar` 注册。
     * @param context 宿主上下文。
     * @return 堆上的窗口，所有权交给宿主。
     */
    static WidgetWindow* create(WidgetContext* context);

#ifdef MYDOCK_TESTING
    /// @brief 当前缓存的柱状几何（测试用）。
    QList<QRect> barsForTesting() const;

    /// @brief 33 ms 刷新定时器是否在跑（测试用）。
    bool frameTimerActiveForTesting() const;

    /// @brief 当前频段幅度（测试用）。
    QList<qreal> levelsForTesting() const;

    /**
     * @brief 模拟采集线程送来一帧（测试用）。
     * @param samples 单声道采样。
     * @param count 采样点数。
     * @note 走的是与真实回调完全相同的路径（同一把锁、同一份环形缓冲）。
     */
    void feedFramesForTesting(const float* samples, qsizetype count);

    /// @brief 手动走一次 33 ms 定时器的逻辑（测试用）。
    void frameTickForTesting();

    /// @brief 手动走一次 250 ms 维护定时器的逻辑（测试用）。
    void maintenanceTickForTesting();

    /// @brief 手动停掉 33 ms 定时器（测试用：模拟「已因静音停刷」的状态）。
    void stopFrameTimerForTesting();

    /// @brief 停掉真实采集（测试用：让用例的输入完全确定，不受桌面正在播的声音影响）。
    void stopCaptureForTesting();
#endif

protected:
    /// @brief 解析设置、建定时器、启动采集。
    void applySettings(const QJsonObject& settings) override;

    /// @brief 换肤后重建柱状颜色（透明度与文字色一致）。
    void onSkinChanged(const render::SkinSpec& skin) override;

    /// @brief 卸载：停定时器、停采集、清空柱状几何。
    void onDispose() override;

    /**
     * @brief 绘制频谱柱（每帧在绘制路径里调用）。
     * @param painter 画笔，坐标系是窗口坐标。
     * @param contentRect 内容区矩形。
     * @warning 只做 `fillRect`：柱状几何是数据更新时算好的缓存。
     */
    void paintContent(QPainter& painter, const QRect& contentRect) override;

    /// @brief 尺寸变化后重算柱状几何。
    void resizeEvent(QResizeEvent* event) override;

    /// @brief 显示后补一次几何（内容区在显示后才最终确定）。
    void showEvent(QShowEvent* event) override;

private:
    /**
     * @brief 采集线程回调的实现：拷进环形缓冲 + 更新帧时间。
     * @param samples 单声道采样，回调期间有效。
     * @param count 采样点数。
     * @warning 在采集线程执行：禁止碰 QWidget/QPixmap、禁止分配、禁止回投 GUI。
     */
    void appendFrames(const float* samples, qsizetype count);

    /**
     * @brief 取走环形缓冲里最新的若干采样。
     * @param destination 目标缓冲，长度至少 `capacity`。
     * @param capacity 最多取多少点。
     * @return 实际取到的点数；缓冲为空时返回 0。
     */
    qsizetype takeLatestSamples(float* destination, qsizetype capacity);

    /**
     * @brief 把环形缓冲里的新数据过一遍 FFT 并刷新柱状缓存。
     * @param nowMs 当前时刻，用于更新「最后一次有声音」。
     * @return 本轮确实算了新的频段幅度时返回 true。
     * @note 33 ms 定时器与 250 ms 维护定时器共用它：两者的声音判据因此完全一致。
     */
    bool processPendingSamples(qint64 nowMs);

    /// @brief 33 ms 定时器的回调：取新数据 → FFT → 重算柱状几何 → 判静音。
    void onFrameTick();

    /// @brief 250 ms 维护定时器的回调：复查采样率、重试采集、静音后恢复。
    void onMaintenanceTick();

    /**
     * @brief 按节流窗口尝试启动采集。
     * @note 时间戳在调用**之前**写入：`AudioLoopback::start()` 最多阻塞 2 秒，
     *       返回后再取时间会把节流窗口吃掉，两次尝试就会挤在一起。
     */
    void maybeStartCapture();

    /// @brief 真正启动采集（不做节流，`maybeStartCapture()` 调用）；失败只记限流 debug。
    void startCapture();

    /// @brief 注册 33 ms 刷新定时器（已在跑时无操作），并清掉上一轮累积的窗口样本。
    void startFrameTimer();

    /// @brief 注销 33 ms 刷新定时器。
    void stopFrameTimer();

    /// @brief 按当前内容区与频段幅度重算柱状几何缓存。
    void rebuildBarRects();

    /// @brief 停定时器并停止采集（`onDispose()` 与析构共用）。
    void releaseResources();

    /**
     * @brief 写一条限流 debug 日志。
     * @param message 日志正文。
     * @note 采集失败在这种场景下会每秒重复发生，必须限流，否则日志会刷屏。
     */
    void logDebug(const QString& message);

    win::AudioLoopback m_loopback;          ///< WASAPI 回环采集器
    SpectrumAnalyzer m_analyzer;            ///< FFT 与对数频段（内部累积一窗）
    SpectrumSettings m_settings;            ///< 当前设置
    QList<qreal> m_levels;                  ///< 当前频段幅度（柱高来源）
    QList<QRect> m_barRects;                ///< 柱状几何缓存（数据更新时重算）
    QColor m_barColor;                      ///< 柱体颜色（已按皮肤透明度折算）
    QElapsedTimer m_clock;                  ///< 单调时钟：帧时间、静音判定、日志限流共用
    WidgetTimerId m_frameTimerId{0};        ///< 33 ms 刷新定时器句柄；0 表示已停
    WidgetTimerId m_maintenanceTimerId{0};  ///< 250 ms 维护定时器句柄
    bool m_disposed{false};                 ///< 是否已卸载

    QMutex m_ringMutex;                                 ///< 保护环形缓冲与帧时间
    std::array<float, kSpectrumRingCapacity> m_ring{};  ///< 环形采样缓冲
    qsizetype m_ringWrite{0};                           ///< 环形缓冲的写入位置
    qsizetype m_ringFilled{0};                          ///< 环形缓冲里已有的点数
    qint64 m_ringTotalSamples{0};                       ///< 累计到达的采样点数（判断是否有新数据）
    qint64 m_lastFrameMs{0};                            ///< 最后一帧到达时刻（受 m_ringMutex 保护）
    std::array<float, kSpectrumFftSize> m_scratch{};    ///< 取帧用的预分配缓冲（零分配）

    qint64 m_lastProcessedSamples{0};  ///< 上次处理时的累计采样点数
    qint64 m_lastSoundMs{0};           ///< 最后一次「有声音」的时刻（GUI 线程）
    qint64 m_lastStartAttemptMs{kSpectrumStartAttemptUnset};  ///< 上次尝试启动采集的时刻
    qint64 m_lastLogMs{0};                                    ///< 上次写日志的时刻（限流）
};
}  // namespace my_dock::widgets
