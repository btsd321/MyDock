/**
 * @file   SpectrumAnalyzer.hpp
 * @brief  频谱分析：1024 点 FFT 换算成 N 个对数频段的幅度，只依赖 QtCore。
 *
 * @details
 * `spectrum` 小部件的数学层（契约 [docs/widget-host.md] §7）：
 * - 固定 1024 点、自实现的迭代 radix-2 FFT + 周期 Hann 窗，不引入第三方库；
 * - 频段按 20 Hz–20 kHz 对数分频，频段数由设置给出并夹到 16–64；
 * - 每个频段取该段内频点的**峰值幅度**，按满幅正弦归一化到 0..1；
 * - 相邻帧做指数平滑，默认系数 0.5（约两帧跟上，30 fps 下约 66 ms），避免柱状图抖动。
 *
 * **内部累积**：`process()` 把新样本追加进一个 1024 点环形缓冲，只有缓冲攒满一窗时
 * 才做一次 FFT 并推进平滑；不足一窗时原样返回上一次的结果。这是因为 WASAPI 共享模式
 * 一个 10 ms 包只有 480 点，若直接对半窗做 FFT，等于只乘上了 Hann 的上升半窗，
 * 主瓣变宽、泄漏严重；攒满一窗后每个样本都用完整的窗函数。
 *
 * 与 Win32 完全解耦：采样数据由 `AudioLoopback` 之类的采集层给出，
 * 本类只做纯数学，因此可以无 GUI、无音频设备直接单测。
 *
 * @note
 * - 调用方按数据到达的节奏喂样本即可（例如每 33 ms 喂一次这段时间收到的全部样本），
 *   不需要自己凑 1024 点；两次调用之间缓冲会保留上一次的尾部样本，窗口是滑动的。
 * - 采样率默认 48 kHz（Windows 共享模式最常见的混音采样率）；实际设备可能是 44.1 kHz，
 *   调用方应把 `AudioLoopback::sampleRate()` 的结果通过 `setSampleRate()` 告知，
 *   否则高频段的中心频率会整体偏移。
 * - `setBands()` 会重建频段边界**并清零平滑状态**（频段数变了，旧的平滑值没有对应关系）；
 *   `setSampleRate()` 只重建频段边界、**保留平滑状态**（换设备不该让柱子突然归零）。
 * - 非有限值（NaN / Inf）在入口按静音处理，一帧脏数据不会污染后续输出。
 * - `process()` 返回的是线性幅度：满幅正弦约 1.0，弱信号按比例变小；
 *   需要视觉上的对数观感时由绘制层自己取幂次或增益。
 *
 * @warning `process()` 不是线程安全的：同一个实例只在采集线程或只在 GUI 线程使用，
 *          跨线程请各持一个实例（或加锁）。
 */
#pragma once

#include <QList>
#include <QtGlobal>
#include <array>
#include <complex>

namespace my_dock::widgets
{
/// FFT 点数：固定 1024（音乐频谱的常用折中，频率分辨率 48 kHz / 1024 ≈ 46.9 Hz）。
inline constexpr qint32 kSpectrumFftSize = 1024;

/// 默认频段数（契约 §7 的默认值）。
inline constexpr qint32 kSpectrumDefaultBands = 32;

/// 频段下界频率（Hz）。
inline constexpr qreal kSpectrumMinFrequencyHz = 20.0;

/// 频段上界频率（Hz）。
inline constexpr qreal kSpectrumMaxFrequencyHz = 20000.0;

/// 默认采样率（Hz）：Windows 共享模式混音一般是 48 kHz。
inline constexpr qreal kSpectrumDefaultSampleRate = 48000.0;

/// 采样率下界（Hz）：低于它的设备不存在，按异常值退回默认值。
inline constexpr qreal kSpectrumMinSampleRateHz = 8000.0;

/// 采样率上界（Hz）。
inline constexpr qreal kSpectrumMaxSampleRateHz = 384000.0;

/// 默认指数平滑系数：越大越跟手、越小越平滑。
inline constexpr qreal kSpectrumDefaultSmoothing = 0.5;

/**
 * @brief 频谱分析器：按到达节奏喂 float 采样，返回 N 个 0..1 幅度。
 */
class SpectrumAnalyzer
{
public:
    /**
     * @brief 构造分析器并预计算窗函数、位反转表与旋转因子。
     * @param bands 期望的频段数；越界时夹到 16–64。
     */
    explicit SpectrumAnalyzer(qint32 bands = kSpectrumDefaultBands);

    Q_DISABLE_COPY(SpectrumAnalyzer)

    /**
     * @brief 当前频段数。
     * @return 16–64 之间的频段数。
     */
    qint32 bands() const;

    /**
     * @brief 设置频段数。
     * @param bands 期望的频段数；越界时夹到 16–64。
     * @note 频段数变化会重建频段边界并清零平滑状态；累积的历史采样保留，相同值不做任何事。
     */
    void setBands(qint32 bands);

    /**
     * @brief 当前采样率。
     * @return 采样率（Hz）。
     */
    qreal sampleRate() const;

    /**
     * @brief 设置输入采样率，用于把频段边界换算成 FFT 频点。
     * @param sampleRateHz 采样率（Hz）；非法值（NaN、非正数）退回默认 48 kHz，
     *                     合法值夹到 `kSpectrumMinSampleRateHz`–`kSpectrumMaxSampleRateHz`。
     */
    void setSampleRate(qreal sampleRateHz);

    /**
     * @brief 当前指数平滑系数。
     * @return 0.01–1.0 之间的系数。
     */
    qreal smoothing() const;

    /**
     * @brief 设置指数平滑系数。
     * @param smoothing 新帧在结果里的权重，越大越跟手；夹到 0.01–1.0，
     *                  NaN 等非法值直接忽略（保留原系数）。
     */
    void setSmoothing(qreal smoothing);

    /**
     * @brief 清空累积的历史采样、平滑状态与上一次输出。
     * @note 静音后重新开始、或窗口重建时调用，避免残留的历史高点与旧窗口样本。
     */
    void reset();

    /**
     * @brief 追加一批采样，攒满一窗后计算新的频段幅度。
     * @param samples 单声道 float 采样；空指针或 `count <= 0` 视为「本帧没有新数据」。
     * @param count 采样点个数；超过一窗时只保留最新的 1024 点。
     * @return 长度为 `bands()` 的幅度列表。**累积不足一窗时返回上一次的结果且不推进平滑**；
     *         攒满一窗后返回本窗的新结果。
     */
    QList<qreal> process(const float* samples, qsizetype count);

    /**
     * @brief 最近一次 FFT 的输出。
     * @return 长度为 `bands()` 的幅度列表；还没攒满过一窗时全为 0。
     */
    QList<qreal> levels() const;

private:
    /**
     * @brief 预计算 Hann 窗、幅度归一化系数、位反转表与旋转因子表。
     */
    void prepareWindow();

    /**
     * @brief 就地对 `m_fft` 做迭代 radix-2 正向 FFT。
     */
    void transform();

    /**
     * @brief 按当前频段数与采样率重建每个频段对应的 FFT 频点区间。
     */
    void rebuildBandRanges();

    qint32 m_bands{kSpectrumDefaultBands};                              ///< 频段数，已夹到合法区间
    qreal m_sampleRate{kSpectrumDefaultSampleRate};                     ///< 输入采样率（Hz）
    qreal m_smoothing{kSpectrumDefaultSmoothing};                       ///< 指数平滑系数
    std::array<qreal, kSpectrumFftSize> m_window{};                     ///< 周期 Hann 窗系数
    std::array<float, kSpectrumFftSize> m_history{};                    ///< 历史采样（环形缓冲）
    std::array<qint32, kSpectrumFftSize> m_bitReverse{};                ///< 位反转置换表
    std::array<std::complex<qreal>, kSpectrumFftSize / 2> m_twiddle{};  ///< 旋转因子表
    std::array<std::complex<qreal>, kSpectrumFftSize> m_fft{};          ///< FFT 工作区
    qreal m_amplitudeScale{0.0};  ///< 满幅正弦的归一化系数（2 / Σw）
    qsizetype m_historyCount{0};  ///< 已累积的有效采样数（≤ kSpectrumFftSize）
    qsizetype m_writeIndex{0};    ///< 环形缓冲的写入位置；攒满后它同时也是最旧样本的位置
    QList<qint32> m_binLow;       ///< 每个频段的起始频点（含）
    QList<qint32> m_binHigh;      ///< 每个频段的结束频点（含）
    QList<qreal> m_smoothed;      ///< 平滑后的频段幅度（内部状态）
    QList<qreal> m_levels;        ///< 最近一次输出
};
}  // namespace my_dock::widgets
