/**
 * @file   SpectrumAnalyzer.cpp
 * @brief  SpectrumAnalyzer 的实现：环形累积、Hann 窗、迭代 radix-2 FFT 与对数频段映射。
 *
 * @details
 * 采样进入后先追加到 1024 点环形缓冲（`m_history`），只有缓冲攒满一窗时才做 FFT：
 * WASAPI 共享模式一个 10 ms 包只有 480 点，若直接对半窗做 FFT，等于只乘上了 Hann 的
 * 上升半窗，主瓣会明显变宽、泄漏变严重。攒满一窗后每个样本都用完整的窗函数，
 * 两次调用之间缓冲保留尾部样本，窗口自然滑动。
 *
 * FFT 用最朴素的迭代 radix-2（Cooley–Tukey）：位反转置换 + 逐级蝶形，
 * 1024 点共 10 级、每级 512 个蝶形，单帧约 5 万次浮点运算，
 * 30 fps 下开销可以忽略，因此没有引入任何第三方库或 SIMD。
 *
 * 幅度归一化：窗函数下满幅正弦的单边幅度是 `2·|X| / Σw`，
 * 用这个系数换算后，满幅单频信号在对应频段上接近 1.0，直接就是 0..1 的柱子高度。
 *
 * 频段映射：第 i 段的边界是 `20 Hz × (fHigh/20)^(i/N)`，
 * 段内取峰值幅度（而不是求和）：高频段跨很多频点，求和会把单频信号摊薄成一片低值。
 *
 * @note 低频段可能比频率分辨率还窄（例如 32 段时第 0 段只有 4 Hz 宽，
 *       而 48 kHz / 1024 点的分辨率是 46.9 Hz），此时该段回落到最近的可用频点，
 *       因此最低几段会显示同一个频点的能量——这是分辨率限制，不是 bug。
 *
 * @warning `std::complex` 只出现在实现内部，接口一律是 Qt 类型（见 cpp-typle.md §2.2）。
 */
#include <QList>
#include <QtGlobal>
#include <cmath>
#include <complex>
#include <utility>

#include "widgets/host/SpectrumAnalyzer.hpp"
#include "widgets/host/WidgetTypes.hpp"

namespace my_dock::widgets
{
namespace
{
/// 圆周率：MSVC 的 `<cmath>` 默认不定义 `M_PI`（要额外宏），这里自己给常量。
constexpr qreal kPi = 3.14159265358979323846;

/// 平滑系数下限：再小的话静音后要好几秒才归零，观感像卡住。
constexpr qreal kMinSmoothing = 0.01;

/**
 * @brief 把频段数夹到契约允许的区间。
 * @param bands 任意频段数。
 * @return 16–64 之间的频段数。
 */
qint32 clampBands(qint32 bands)
{
    return qBound(kMinSpectrumBands, bands, kMaxSpectrumBands);
}
}  // namespace

SpectrumAnalyzer::SpectrumAnalyzer(qint32 bands)
    : m_bands(clampBands(bands)),
      m_sampleRate(kSpectrumDefaultSampleRate),
      m_smoothing(kSpectrumDefaultSmoothing)
{
    m_smoothed = QList<qreal>(m_bands, 0.0);
    m_levels = QList<qreal>(m_bands, 0.0);
    prepareWindow();
    rebuildBandRanges();
}

qint32 SpectrumAnalyzer::bands() const
{
    return m_bands;
}

void SpectrumAnalyzer::setBands(qint32 bands)
{
    const qint32 clamped = clampBands(bands);
    if (clamped == m_bands)
    {
        return;
    }

    m_bands = clamped;
    // 频段数变了，旧的平滑值没有对应关系，直接清零重新积累；历史采样与频段划分无关，保留
    m_smoothed = QList<qreal>(m_bands, 0.0);
    m_levels = QList<qreal>(m_bands, 0.0);
    rebuildBandRanges();
}

qreal SpectrumAnalyzer::sampleRate() const
{
    return m_sampleRate;
}

void SpectrumAnalyzer::setSampleRate(qreal sampleRateHz)
{
    qreal clamped = sampleRateHz;
    if (!qIsFinite(clamped) || clamped <= 0.0)
    {
        clamped = kSpectrumDefaultSampleRate;
    }
    clamped = qBound(kSpectrumMinSampleRateHz, clamped, kSpectrumMaxSampleRateHz);
    if (qFuzzyCompare(clamped, m_sampleRate))
    {
        return;
    }

    m_sampleRate = clamped;
    // 频点与频率的换算变了，频段边界必须重建；平滑状态与频段数无关，保留
    rebuildBandRanges();
}

qreal SpectrumAnalyzer::smoothing() const
{
    return m_smoothing;
}

void SpectrumAnalyzer::setSmoothing(qreal smoothing)
{
    if (!qIsFinite(smoothing))
    {
        return;
    }
    m_smoothing = qBound(kMinSmoothing, smoothing, 1.0);
}

void SpectrumAnalyzer::reset()
{
    m_history.fill(0.0F);
    m_historyCount = 0;
    m_writeIndex = 0;
    m_smoothed.fill(0.0);
    m_levels.fill(0.0);
}

QList<qreal> SpectrumAnalyzer::process(const float* samples, qsizetype count)
{
    // 没有新数据时原样返回上一次结果：不推进平滑，也不重复用同一窗做 FFT
    if (samples == nullptr || count <= 0)
    {
        return m_levels;
    }

    // 超出保留长度的部分没人会用到（窗口只看最新的 1024 点），只追加尾部
    const qsizetype usable = qMin(count, static_cast<qsizetype>(kSpectrumFftSize));
    const qsizetype sourceOffset = count - usable;
    for (qsizetype index = 0; index < usable; ++index)
    {
        const float value = samples[sourceOffset + index];
        // 采集侧可能送来 NaN / Inf（设备异常、错误的位深解读）：入口就按静音处理，
        // 否则一个非有限值会污染整帧 FFT，让所有频段变成 NaN
        m_history[static_cast<qsizetype>(m_writeIndex)] = qIsFinite(value) ? value : 0.0F;
        m_writeIndex = (m_writeIndex + 1) % kSpectrumFftSize;
        if (m_historyCount < kSpectrumFftSize)
        {
            ++m_historyCount;
        }
    }

    if (m_historyCount < kSpectrumFftSize)
    {
        // 还没攒满一窗：返回上一次结果，平滑状态不动
        return m_levels;
    }

    // 攒满一窗：按时间顺序（最旧 → 最新）铺进 FFT 工作区并加窗。
    // 缓冲满时 m_writeIndex 正好指向最旧样本
    for (qsizetype index = 0; index < kSpectrumFftSize; ++index)
    {
        const qsizetype source = (m_writeIndex + index) % kSpectrumFftSize;
        m_fft[index] =
            std::complex<qreal>(static_cast<qreal>(m_history[source]) * m_window[index], 0.0);
    }

    transform();

    // 逐频段取峰值幅度：高频段跨很多频点，求和会把单频信号摊薄成一片低值
    for (qint32 band = 0; band < m_bands; ++band)
    {
        qreal peak = 0.0;
        const qint32 firstBin = m_binLow[band];
        const qint32 lastBin = m_binHigh[band];
        for (qint32 bin = firstBin; bin <= lastBin; ++bin)
        {
            const qreal amplitude = std::abs(m_fft[static_cast<qsizetype>(bin)]) * m_amplitudeScale;
            peak = qMax(peak, amplitude);
        }

        // 指数平滑：新帧权重 m_smoothing，旧值保留 1 - m_smoothing，
        // 默认 0.5 时两帧内基本跟上，静音后也按同一速度衰减
        const qreal target = qBound(0.0, peak, 1.0);
        const qreal previous = m_smoothed[band];
        m_smoothed[band] = m_smoothing * target + (1.0 - m_smoothing) * previous;
        m_levels[band] = qBound(0.0, m_smoothed[band], 1.0);
    }
    return m_levels;
}

QList<qreal> SpectrumAnalyzer::levels() const
{
    return m_levels;
}

void SpectrumAnalyzer::prepareWindow()
{
    // 周期 Hann 窗：w[n] = 0.5 - 0.5·cos(2πn/N)，第一旁瓣 -31 dB，足够压制泄漏
    qreal windowSum = 0.0;
    for (qsizetype index = 0; index < kSpectrumFftSize; ++index)
    {
        const qreal phase =
            2.0 * kPi * static_cast<qreal>(index) / static_cast<qreal>(kSpectrumFftSize);
        m_window[index] = 0.5 - 0.5 * std::cos(phase);
        windowSum += m_window[index];
    }
    // 满幅正弦的单边幅度 = 2·|X| / Σw；窗口总是满的（不足一窗不做 FFT），用整帧系数即可
    m_amplitudeScale = windowSum > 0.0 ? 2.0 / windowSum : 0.0;

    // 位反转位数由点数推导：1024 = 2^10，改点数时不需要手改这里
    qint32 bitCount = 0;
    while ((1 << bitCount) < kSpectrumFftSize)
    {
        ++bitCount;
    }
    for (qsizetype index = 0; index < kSpectrumFftSize; ++index)
    {
        qint32 reversed = 0;
        qint32 value = static_cast<qint32>(index);
        for (qint32 bit = 0; bit < bitCount; ++bit)
        {
            reversed = (reversed << 1) | (value & 1);
            value >>= 1;
        }
        m_bitReverse[index] = reversed;
    }

    // 旋转因子表：exp(-2πi·j/N)，j < N/2；第 len 级蝶形用表中的 j·(N/len) 项
    for (qsizetype index = 0; index < kSpectrumFftSize / 2; ++index)
    {
        const qreal angle =
            -2.0 * kPi * static_cast<qreal>(index) / static_cast<qreal>(kSpectrumFftSize);
        m_twiddle[index] = std::complex<qreal>(std::cos(angle), std::sin(angle));
    }
}

void SpectrumAnalyzer::transform()
{
    // 位反转置换：把输入按二进制位倒序重排，之后逐级蝶形不需要递归
    for (qsizetype index = 0; index < kSpectrumFftSize; ++index)
    {
        const qsizetype reversed = m_bitReverse[index];
        if (index < reversed)
        {
            std::swap(m_fft[index], m_fft[reversed]);
        }
    }

    // 逐级蝶形：length 从 2 倍增到点数，每级合并两个 length/2 的块
    for (qint32 length = 2; length <= kSpectrumFftSize; length <<= 1)
    {
        const qint32 half = length / 2;
        const qint32 stride = kSpectrumFftSize / length;
        for (qint32 start = 0; start < kSpectrumFftSize; start += length)
        {
            for (qint32 offset = 0; offset < half; ++offset)
            {
                const std::complex<qreal> twiddle = m_twiddle[offset * stride];
                const std::complex<qreal> even = m_fft[start + offset];
                const std::complex<qreal> odd = m_fft[start + offset + half] * twiddle;
                m_fft[start + offset] = even + odd;
                m_fft[start + offset + half] = even - odd;
            }
        }
    }
}

void SpectrumAnalyzer::rebuildBandRanges()
{
    // 有效频点上限：Nyquist 就是第 N/2 个频点，取 N/2 - 1 避开它
    constexpr qint32 kLastBin = kSpectrumFftSize / 2 - 1;
    const qreal binWidth = m_sampleRate / static_cast<qreal>(kSpectrumFftSize);
    // 频段上界不超过 Nyquist：44.1 kHz 采样时 20 kHz 附近已经到顶
    const qreal upperLimit = qMin(kSpectrumMaxFrequencyHz, m_sampleRate / 2.0);
    const qreal ratio =
        upperLimit > kSpectrumMinFrequencyHz ? upperLimit / kSpectrumMinFrequencyHz : 1.0;

    m_binLow.resize(m_bands);
    m_binHigh.resize(m_bands);
    for (qint32 band = 0; band < m_bands; ++band)
    {
        const qreal bandCount = static_cast<qreal>(m_bands);
        const qreal lowEdge =
            kSpectrumMinFrequencyHz * std::pow(ratio, static_cast<qreal>(band) / bandCount);
        const qreal highEdge =
            kSpectrumMinFrequencyHz * std::pow(ratio, static_cast<qreal>(band + 1) / bandCount);

        qint32 lowBin = static_cast<qint32>(std::ceil(lowEdge / binWidth));
        qint32 highBin = static_cast<qint32>(std::ceil(highEdge / binWidth)) - 1;
        lowBin = qBound(1, lowBin, kLastBin);
        highBin = qBound(1, highBin, kLastBin);
        if (highBin < lowBin)
        {
            // 频段比频率分辨率还窄（低频段常见）：回落到离它最近的频点
            const qint32 nearest =
                qBound(1, static_cast<qint32>(qRound(lowEdge / binWidth)), kLastBin);
            lowBin = nearest;
            highBin = nearest;
        }
        m_binLow[band] = lowBin;
        m_binHigh[band] = highBin;
    }
}
}  // namespace my_dock::widgets
