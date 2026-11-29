/**
 * @file   tst_spectrumanalyzer.cpp
 * @brief  SpectrumAnalyzer 单元测试：逐频段断言、内部累积、绝对幅度与脏数据处理。
 *
 * @details
 * 纯数学用例：不需要音频设备、窗口或 Win32，直接在 ctest 里跑。断言策略：
 * - 440 Hz / 1 kHz 正弦的能量峰值落在对应频段，且显著高于其它频段；
 * - 满幅正弦的峰值 level 必须接近 1.0（±15%），锁住全局归一化尺度；
 * - 换采样率（44.1 kHz / 8 kHz）后频段边界跟着重建，峰值段仍正确；
 * - 不足一窗（1024 点）时返回上一次结果、不推进平滑；分两批攒满后才出频谱；
 * - 静音输出接近 0，响度突然消失后按指数平滑单调衰减；
 * - NaN / Inf 帧输出全 0 且下一帧正常恢复；频段数越界被夹到 16–64；
 * - 换频段数后输出长度与平滑状态按新频段重建。
 */
#include <QList>
#include <QString>
#include <QtGlobal>
#include <QtNumeric>
#include <cmath>
#include <limits>

#include <QtTest/QtTest>

#include "widgets/host/SpectrumAnalyzer.hpp"
#include "widgets/host/WidgetTypes.hpp"

namespace
{
/// 圆周率：MSVC 的 `<cmath>` 默认不定义 `M_PI`，这里给常量（与分析器的实现保持一致）。
constexpr qreal kPi = 3.14159265358979323846;

/// 测试用采样率（Hz）：与 Windows 共享模式最常见的 48 kHz 一致。
constexpr qreal kTestSampleRate = 48000.0;

/// 每帧采样点数：与分析器的 FFT 点数一致，正好是一窗。
constexpr qsizetype kFrameSize = my_dock::widgets::kSpectrumFftSize;

/**
 * @brief 生成一段满幅正弦波。
 * @param frequencyHz 频率（Hz）。
 * @param frameCount 采样点个数。
 * @param sampleRate 采样率（Hz）。
 * @return 单声道 float 采样。
 */
QList<float> makeSine(qreal frequencyHz, qsizetype frameCount, qreal sampleRate = kTestSampleRate)
{
    QList<float> samples(frameCount, 0.0F);
    for (qsizetype index = 0; index < frameCount; ++index)
    {
        const qreal phase = 2.0 * kPi * frequencyHz * static_cast<qreal>(index) / sampleRate;
        samples[index] = static_cast<float>(std::sin(phase));
    }
    return samples;
}

/**
 * @brief 按对数分频公式算某个频率应落在哪个频段。
 * @param frequencyHz 频率（Hz）。
 * @param bands 频段数。
 * @param sampleRate 采样率（Hz）；上界频率会被 Nyquist 夹住。
 * @return 频段下标（从 0 开始）。
 */
qint32 expectedBandIndex(qreal frequencyHz, qint32 bands, qreal sampleRate = kTestSampleRate)
{
    const qreal upperLimit = qMin(my_dock::widgets::kSpectrumMaxFrequencyHz, sampleRate / 2.0);
    const qreal ratio = std::log(frequencyHz / my_dock::widgets::kSpectrumMinFrequencyHz) /
                        std::log(upperLimit / my_dock::widgets::kSpectrumMinFrequencyHz);
    return static_cast<qint32>(std::floor(ratio * static_cast<qreal>(bands)));
}

/**
 * @brief 找幅度最大值的下标。
 * @param levels 频段幅度列表。
 * @return 最大值的下标；列表为空时返回 -1。
 */
qsizetype peakIndexOf(const QList<qreal>& levels)
{
    if (levels.isEmpty())
    {
        return -1;
    }
    qsizetype peak = 0;
    for (qsizetype index = 1; index < levels.size(); ++index)
    {
        if (levels[index] > levels[peak])
        {
            peak = index;
        }
    }
    return peak;
}

/**
 * @brief 除峰值频段外的最大幅度。
 * @param levels 频段幅度列表。
 * @param peak 峰值下标。
 * @return 次高幅度；只有一段时返回 0。
 */
qreal secondHighest(const QList<qreal>& levels, qsizetype peak)
{
    qreal second = 0.0;
    for (qsizetype index = 0; index < levels.size(); ++index)
    {
        if (index != peak)
        {
            second = qMax(second, levels[index]);
        }
    }
    return second;
}

/**
 * @brief 校验一组频段值都有限且落在 0..1。
 * @param levels 频段幅度列表。
 * @return 全部合法返回 true。
 */
bool allLevelsBounded(const QList<qreal>& levels)
{
    for (const qreal level : levels)
    {
        if (!qIsFinite(level) || level < 0.0 || level > 1.0)
        {
            return false;
        }
    }
    return true;
}

/**
 * @brief 校验一组频段值全为 0。
 * @param levels 频段幅度列表。
 * @return 全为 0 返回 true。
 */
bool allLevelsZero(const QList<qreal>& levels)
{
    for (const qreal level : levels)
    {
        if (!qFuzzyIsNull(level))
        {
            return false;
        }
    }
    return true;
}
}  // namespace

/**
 * @brief SpectrumAnalyzer 测试夹具。
 */
class SpectrumAnalyzerTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 440 Hz 正弦的峰值落在第 14 段（32 段、48 kHz），且显著高于其它频段。
     */
    void process_sine440_peaksInExpectedBand();

    /**
     * @brief 1 kHz 正弦的峰值落在第 18 段（32 段、48 kHz）。
     */
    void process_sine1000_peaksInExpectedBand();

    /**
     * @brief 满幅正弦的峰值 level 接近 1.0（±15%），锁住全局归一化尺度。
     */
    void process_fullScaleSine_peakNearOne();

    /**
     * @brief 44.1 kHz 采样率下 440 Hz 仍落在第 14 段。
     */
    void process_sine440_at44100_peaksInExpectedBand();

    /**
     * @brief 8 kHz 采样率下频段上界被 Nyquist 夹住，440 Hz 的峰值段仍然正确。
     */
    void process_sine440_at8000_peaksInExpectedBand();

    /**
     * @brief 分两批各喂 512 点：攒满一窗后才出频谱，且峰值频段正确。
     */
    void process_accumulatesUntilFullWindow();

    /**
     * @brief 没有新样本（空指针 / 非正长度）时原样返回上一次结果，不推进平滑。
     */
    void process_noNewData_keepsLevels();

    /**
     * @brief 全 0 输入输出全 0。
     */
    void process_silence_returnsZero();

    /**
     * @brief 响度消失后按指数平滑单调衰减，不会反弹。
     */
    void process_afterLoudFrame_decaysMonotonically();

    /**
     * @brief 全 NaN / Inf 的帧按静音处理，输出全 0（不是被夹成 1.0）。
     */
    void process_allNonFinite_returnsZero();

    /**
     * @brief 含 NaN / Inf 的帧之后，下一帧正常输入必须恢复正常峰值。
     */
    void process_afterNonFiniteFrame_recovers();

    /**
     * @brief 换频段数后输出长度与平滑状态按新频段重建，继续喂能算出正确峰值段。
     */
    void process_afterBandsChange_rebuildsState();

    /**
     * @brief 频段数越界被夹到 16–64，输出长度与 bands() 一致。
     */
    void bands_outOfRange_clamped();

    /**
     * @brief 采样率与平滑系数的非法输入被拒绝或夹取。
     */
    void settings_invalidValues_areClamped();

    /**
     * @brief 空指针、负长度、超长与非有限采样都不崩溃。
     */
    void process_invalidInput_doesNotCrash();

    /**
     * @brief 连续 200 帧正弦后输出仍然有界、不发散。
     */
    void process_repeatedFrames_doNotDiverge();

    /**
     * @brief reset() 清空累积样本、平滑状态与上一次输出。
     */
    void reset_clearsLevels();
};

void SpectrumAnalyzerTest::process_sine440_peaksInExpectedBand()
{
    my_dock::widgets::SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kTestSampleRate);
    const QList<float> frame = makeSine(440.0, kFrameSize);
    const QList<qreal> levels = analyzer.process(frame.constData(), frame.size());

    QCOMPARE(levels.size(), static_cast<qsizetype>(analyzer.bands()));
    // 32 段时 440 Hz 落在第 14 段：对数分频的确定结果，改动分频公式会立刻测出来
    QCOMPARE(expectedBandIndex(440.0, analyzer.bands()), qint32(14));

    const qsizetype peak = peakIndexOf(levels);
    QVERIFY2(peak >= 0, "没有可用频段");
    qInfo() << "440 Hz 峰值段" << peak << "幅度" << levels[peak] << "次高"
            << secondHighest(levels, peak);
    QCOMPARE(peak, static_cast<qsizetype>(expectedBandIndex(440.0, analyzer.bands())));
    QVERIFY2(levels[peak] > 3.0 * secondHighest(levels, peak),
             qPrintable(QStringLiteral("440 Hz 峰值不够突出：%1 vs %2")
                            .arg(levels[peak])
                            .arg(secondHighest(levels, peak))));
}

void SpectrumAnalyzerTest::process_sine1000_peaksInExpectedBand()
{
    my_dock::widgets::SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kTestSampleRate);
    const QList<float> frame = makeSine(1000.0, kFrameSize);
    const QList<qreal> levels = analyzer.process(frame.constData(), frame.size());

    QCOMPARE(expectedBandIndex(1000.0, analyzer.bands()), qint32(18));
    const qsizetype peak = peakIndexOf(levels);
    QVERIFY2(peak >= 0, "没有可用频段");
    qInfo() << "1 kHz 峰值段" << peak << "幅度" << levels[peak] << "次高"
            << secondHighest(levels, peak);
    QCOMPARE(peak, static_cast<qsizetype>(expectedBandIndex(1000.0, analyzer.bands())));
    QVERIFY2(levels[peak] > 3.0 * secondHighest(levels, peak),
             qPrintable(QStringLiteral("1 kHz 峰值不够突出：%1 vs %2")
                            .arg(levels[peak])
                            .arg(secondHighest(levels, peak))));
}

void SpectrumAnalyzerTest::process_fullScaleSine_peakNearOne()
{
    my_dock::widgets::SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kTestSampleRate);
    // 关掉平滑：一窗就得到瞬时幅度，断言的是归一化尺度而不是收敛速度
    analyzer.setSmoothing(1.0);

    const QList<float> frame = makeSine(1000.0, kFrameSize);
    const QList<qreal> levels = analyzer.process(frame.constData(), frame.size());
    const qsizetype peak = peakIndexOf(levels);
    QVERIFY2(peak >= 0, "没有可用频段");
    const qreal peakLevel = levels[peak];
    qInfo() << "满幅正弦峰值段" << peak << "level" << peakLevel;

    // 满幅正弦（幅度 1.0）的峰值必须接近 1.0：低于 0.85 说明归一化少乘了 2 或多除了 Σw，
    // 高于 1.0 说明越界（实现内部会夹到 1.0，所以上界放宽到闭区间）
    QVERIFY2(peakLevel >= 0.85 && peakLevel <= 1.0,
             qPrintable(QStringLiteral("满幅正弦峰值越界：%1（应在 0.85–1.0）").arg(peakLevel)));
    // 同时要求峰值明显高于次高：否则「所有段都是 1.0」也能通过上一条
    QVERIFY2(peakLevel > 3.0 * secondHighest(levels, peak),
             qPrintable(QStringLiteral("峰值不够突出：%1 vs %2")
                            .arg(peakLevel)
                            .arg(secondHighest(levels, peak))));
}

void SpectrumAnalyzerTest::process_sine440_at44100_peaksInExpectedBand()
{
    constexpr qreal kSampleRate = 44100.0;
    my_dock::widgets::SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kSampleRate);
    QCOMPARE(analyzer.sampleRate(), kSampleRate);

    const QList<float> frame = makeSine(440.0, kFrameSize, kSampleRate);
    const QList<qreal> levels = analyzer.process(frame.constData(), frame.size());
    const qsizetype peak = peakIndexOf(levels);
    qInfo() << "44.1 kHz / 440 Hz 峰值段" << peak << "幅度" << levels[peak];
    // 44.1 kHz 时上界仍是 20 kHz，440 Hz 依然落在第 14 段
    QCOMPARE(peak, static_cast<qsizetype>(expectedBandIndex(440.0, analyzer.bands(), kSampleRate)));
    QCOMPARE(peak, qsizetype(14));
}

void SpectrumAnalyzerTest::process_sine440_at8000_peaksInExpectedBand()
{
    constexpr qreal kSampleRate = 8000.0;
    my_dock::widgets::SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kSampleRate);

    const QList<float> frame = makeSine(440.0, kFrameSize, kSampleRate);
    const QList<qreal> levels = analyzer.process(frame.constData(), frame.size());
    const qsizetype peak = peakIndexOf(levels);
    QVERIFY2(peak >= 0, "没有可用频段");
    qInfo() << "8 kHz / 440 Hz 峰值段" << peak << "幅度" << levels[peak];
    // 8 kHz 采样时 Nyquist 只有 4 kHz，频段上界被夹住，预期段号随之变化
    QCOMPARE(peak, static_cast<qsizetype>(expectedBandIndex(440.0, analyzer.bands(), kSampleRate)));
    QVERIFY(levels[peak] > 3.0 * secondHighest(levels, peak));
}

void SpectrumAnalyzerTest::process_accumulatesUntilFullWindow()
{
    my_dock::widgets::SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kTestSampleRate);

    // WASAPI 共享模式一个 10 ms 包只有 480 点：把一窗正弦拆成两个半窗分两次喂
    const QList<float> frame = makeSine(1000.0, kFrameSize);
    const qsizetype half = kFrameSize / 2;
    const QList<float> firstHalf = frame.mid(0, half);
    const QList<float> secondHalf = frame.mid(half);

    const QList<qreal> afterFirst = analyzer.process(firstHalf.constData(), firstHalf.size());
    QCOMPARE(afterFirst.size(), static_cast<qsizetype>(analyzer.bands()));
    // 只有半窗：不出频谱，不推进平滑，输出仍是初值 0
    QVERIFY2(allLevelsZero(afterFirst), "半窗时就出频谱了，说明累积逻辑没生效");

    const QList<qreal> afterSecond = analyzer.process(secondHalf.constData(), secondHalf.size());
    const qsizetype peak = peakIndexOf(afterSecond);
    QVERIFY2(peak >= 0, "没有可用频段");
    qInfo() << "两批 512 点后的峰值段" << peak << "幅度" << afterSecond[peak];
    // 攒满一窗后峰值段必须正确：说明两批样本是按时间顺序拼起来的，不是只用了后一半
    QCOMPARE(peak, static_cast<qsizetype>(expectedBandIndex(1000.0, analyzer.bands())));
    QVERIFY(afterSecond[peak] > 0.3);
}

void SpectrumAnalyzerTest::process_noNewData_keepsLevels()
{
    my_dock::widgets::SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kTestSampleRate);
    const QList<float> frame = makeSine(1000.0, kFrameSize);

    // 先攒满一窗，拿到非零输出
    const QList<qreal> full = analyzer.process(frame.constData(), frame.size());
    const qsizetype peak = peakIndexOf(full);
    QVERIFY2(peak >= 0, "没有可用频段");
    QVERIFY(full[peak] > 0.1);

    // 没有新样本时（空指针 / 非正长度）必须原样返回上一次结果、不推进平滑：
    // 否则小部件停刷后每次空调用都会让柱子自己衰减
    const QList<qreal> afterNull = analyzer.process(nullptr, 0);
    QCOMPARE(afterNull.size(), static_cast<qsizetype>(analyzer.bands()));
    for (qsizetype index = 0; index < afterNull.size(); ++index)
    {
        QCOMPARE(afterNull[index], full[index]);
    }

    QList<float> empty;
    const QList<qreal> afterEmpty = analyzer.process(empty.constData(), empty.size());
    for (qsizetype index = 0; index < afterEmpty.size(); ++index)
    {
        QCOMPARE(afterEmpty[index], full[index]);
    }
}

void SpectrumAnalyzerTest::process_silence_returnsZero()
{
    my_dock::widgets::SpectrumAnalyzer analyzer;
    QList<float> silence(kFrameSize, 0.0F);
    const QList<qreal> levels = analyzer.process(silence.constData(), silence.size());

    QCOMPARE(levels.size(), static_cast<qsizetype>(analyzer.bands()));
    QVERIFY2(allLevelsZero(levels), "静音输出非零");
}

void SpectrumAnalyzerTest::process_afterLoudFrame_decaysMonotonically()
{
    my_dock::widgets::SpectrumAnalyzer analyzer;
    const QList<float> frame = makeSine(1000.0, kFrameSize);
    QList<float> silence(kFrameSize, 0.0F);
    // 先跑两窗让峰值接近稳定值
    analyzer.process(frame.constData(), frame.size());
    QList<qreal> previous = analyzer.process(frame.constData(), frame.size());
    const qsizetype peak = peakIndexOf(previous);
    QVERIFY2(peak >= 0, "没有可用频段");
    QVERIFY(previous[peak] > 0.1);

    // 之后送整窗静音：每个频段都必须单调不增，并在有限窗内衰减到接近 0
    for (qint32 iteration = 0; iteration < 40; ++iteration)
    {
        const QList<qreal> current = analyzer.process(silence.constData(), silence.size());
        for (qsizetype index = 0; index < current.size(); ++index)
        {
            QVERIFY2(current[index] <= previous[index] + 1e-12,
                     qPrintable(QStringLiteral("第 %1 段在静音后反弹：%2 → %3")
                                    .arg(index)
                                    .arg(previous[index])
                                    .arg(current[index])));
        }
        previous = current;
    }
    for (const qreal level : previous)
    {
        QVERIFY2(level < 1e-3, qPrintable(QStringLiteral("静音 40 窗后仍偏亮：%1").arg(level)));
    }
}

void SpectrumAnalyzerTest::process_allNonFinite_returnsZero()
{
    my_dock::widgets::SpectrumAnalyzer analyzer;
    QList<float> dirty(kFrameSize, std::numeric_limits<float>::quiet_NaN());
    dirty[0] = std::numeric_limits<float>::infinity();
    dirty[1] = -std::numeric_limits<float>::infinity();

    const QList<qreal> levels = analyzer.process(dirty.constData(), dirty.size());
    QCOMPARE(levels.size(), static_cast<qsizetype>(analyzer.bands()));
    QVERIFY(allLevelsBounded(levels));
    // 入口把非有限值当静音，而不是让 NaN 一路走到 qBound 里被夹成 1.0
    QVERIFY2(allLevelsZero(levels), "全脏帧应输出全 0");
}

void SpectrumAnalyzerTest::process_afterNonFiniteFrame_recovers()
{
    my_dock::widgets::SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kTestSampleRate);
    const QList<float> frame = makeSine(1000.0, kFrameSize);

    // 先喂一窗含脏值的数据（幅度与正常窗相同，只把几个点换成 NaN / Inf）
    QList<float> dirty = frame;
    dirty[0] = std::numeric_limits<float>::quiet_NaN();
    dirty[100] = std::numeric_limits<float>::infinity();
    dirty[200] = -std::numeric_limits<float>::infinity();
    const QList<qreal> afterDirty = analyzer.process(dirty.constData(), dirty.size());
    QVERIFY(allLevelsBounded(afterDirty));

    // 下一窗正常输入必须回到正确频段与合理幅度，说明状态没有被污染
    const QList<qreal> levels = analyzer.process(frame.constData(), frame.size());
    QVERIFY(allLevelsBounded(levels));
    const qsizetype peak = peakIndexOf(levels);
    QVERIFY2(peak >= 0, "没有可用频段");
    QCOMPARE(peak, static_cast<qsizetype>(expectedBandIndex(1000.0, analyzer.bands())));
    QVERIFY2(levels[peak] > 0.3,
             qPrintable(QStringLiteral("恢复后峰值过低：%1").arg(levels[peak])));
}

void SpectrumAnalyzerTest::process_afterBandsChange_rebuildsState()
{
    using my_dock::widgets::SpectrumAnalyzer;

    SpectrumAnalyzer analyzer(my_dock::widgets::kSpectrumDefaultBands);
    analyzer.setSampleRate(kTestSampleRate);
    const QList<float> frame = makeSine(1000.0, kFrameSize);

    const QList<qreal> before = analyzer.process(frame.constData(), frame.size());
    const qsizetype peakBefore = peakIndexOf(before);
    QVERIFY2(peakBefore >= 0, "没有可用频段");
    QVERIFY(before[peakBefore] > 0.1);

    // 换到 64 段：输出长度重建，平滑状态清零（否则旧 32 段的值会残留在前 32 项里）
    analyzer.setBands(my_dock::widgets::kMaxSpectrumBands);
    QCOMPARE(analyzer.bands(), my_dock::widgets::kMaxSpectrumBands);
    QCOMPARE(analyzer.levels().size(), static_cast<qsizetype>(my_dock::widgets::kMaxSpectrumBands));
    QVERIFY2(allLevelsZero(analyzer.levels()), "换频段数后平滑状态没有清零");

    // 继续喂一窗：新频段划分下峰值段正确、幅度合理
    const QList<qreal> after = analyzer.process(frame.constData(), frame.size());
    QCOMPARE(after.size(), static_cast<qsizetype>(my_dock::widgets::kMaxSpectrumBands));
    const qsizetype peakAfter = peakIndexOf(after);
    QVERIFY2(peakAfter >= 0, "换频段后没有可用频段");
    QCOMPARE(peakAfter, static_cast<qsizetype>(
                            expectedBandIndex(1000.0, my_dock::widgets::kMaxSpectrumBands)));
    QVERIFY2(after[peakAfter] > 0.1,
             qPrintable(QStringLiteral("换频段后峰值过低：%1").arg(after[peakAfter])));
}

void SpectrumAnalyzerTest::bands_outOfRange_clamped()
{
    using my_dock::widgets::SpectrumAnalyzer;

    QCOMPARE(SpectrumAnalyzer(1).bands(), my_dock::widgets::kMinSpectrumBands);
    QCOMPARE(SpectrumAnalyzer(1000).bands(), my_dock::widgets::kMaxSpectrumBands);
    QCOMPARE(SpectrumAnalyzer(-5).bands(), my_dock::widgets::kMinSpectrumBands);
    QCOMPARE(SpectrumAnalyzer().bands(), my_dock::widgets::kSpectrumDefaultBands);

    SpectrumAnalyzer analyzer;
    analyzer.setBands(0);
    QCOMPARE(analyzer.bands(), my_dock::widgets::kMinSpectrumBands);
    QCOMPARE(analyzer.levels().size(), static_cast<qsizetype>(analyzer.bands()));

    analyzer.setBands(999);
    QCOMPARE(analyzer.bands(), my_dock::widgets::kMaxSpectrumBands);
    QCOMPARE(analyzer.levels().size(), static_cast<qsizetype>(analyzer.bands()));
}

void SpectrumAnalyzerTest::settings_invalidValues_areClamped()
{
    my_dock::widgets::SpectrumAnalyzer analyzer;
    QCOMPARE(analyzer.sampleRate(), my_dock::widgets::kSpectrumDefaultSampleRate);
    QCOMPARE(analyzer.smoothing(), my_dock::widgets::kSpectrumDefaultSmoothing);

    // 非法采样率退回默认值
    analyzer.setSampleRate(0.0);
    QCOMPARE(analyzer.sampleRate(), my_dock::widgets::kSpectrumDefaultSampleRate);
    analyzer.setSampleRate(-1.0);
    QCOMPARE(analyzer.sampleRate(), my_dock::widgets::kSpectrumDefaultSampleRate);
    // 合法但越界的采样率被夹到公开的上下界
    analyzer.setSampleRate(1000.0);
    QCOMPARE(analyzer.sampleRate(), my_dock::widgets::kSpectrumMinSampleRateHz);
    analyzer.setSampleRate(1000000.0);
    QCOMPARE(analyzer.sampleRate(), my_dock::widgets::kSpectrumMaxSampleRateHz);
    // 44.1 kHz 是合法值，频段边界随之重建
    analyzer.setSampleRate(44100.0);
    QCOMPARE(analyzer.sampleRate(), 44100.0);

    // 平滑系数夹到 0.01–1.0，非法值忽略
    analyzer.setSmoothing(2.0);
    QCOMPARE(analyzer.smoothing(), 1.0);
    analyzer.setSmoothing(-2.0);
    QCOMPARE(analyzer.smoothing(), 0.01);
    analyzer.setSmoothing(qQNaN());
    QCOMPARE(analyzer.smoothing(), 0.01);
}

void SpectrumAnalyzerTest::process_invalidInput_doesNotCrash()
{
    my_dock::widgets::SpectrumAnalyzer analyzer;
    const qsizetype expectedSize = static_cast<qsizetype>(analyzer.bands());

    // 空指针 / 非正长度：视为「本帧没有新数据」，只返回上一次结果
    QCOMPARE(analyzer.process(nullptr, 0).size(), expectedSize);
    QCOMPARE(analyzer.process(nullptr, 4096).size(), expectedSize);
    QCOMPARE(analyzer.process(nullptr, -1).size(), expectedSize);

    // 超长输入：只保留最新的 1024 点，攒满后正常出频谱
    const QList<float> longFrame = makeSine(1000.0, 4096);
    const QList<qreal> afterLong = analyzer.process(longFrame.constData(), longFrame.size());
    QCOMPARE(afterLong.size(), expectedSize);
    QVERIFY(allLevelsBounded(afterLong));

    // 不足一窗：累积但不崩溃
    my_dock::widgets::SpectrumAnalyzer shortAnalyzer;
    const QList<float> shortFrame = makeSine(1000.0, 100);
    const QList<qreal> afterShort =
        shortAnalyzer.process(shortFrame.constData(), shortFrame.size());
    QCOMPARE(afterShort.size(), expectedSize);
    QVERIFY(allLevelsZero(afterShort));
}

void SpectrumAnalyzerTest::process_repeatedFrames_doNotDiverge()
{
    my_dock::widgets::SpectrumAnalyzer analyzer;
    const QList<float> frame = makeSine(1000.0, kFrameSize);

    for (qint32 iteration = 0; iteration < 200; ++iteration)
    {
        const QList<qreal> levels = analyzer.process(frame.constData(), frame.size());
        QCOMPARE(levels.size(), static_cast<qsizetype>(analyzer.bands()));
        QVERIFY2(allLevelsBounded(levels), "频段幅度越界或非有限");
    }
}

void SpectrumAnalyzerTest::reset_clearsLevels()
{
    my_dock::widgets::SpectrumAnalyzer analyzer;
    const QList<float> frame = makeSine(440.0, kFrameSize);
    analyzer.process(frame.constData(), frame.size());

    const QList<qreal> beforeReset = analyzer.levels();
    const qsizetype peak = peakIndexOf(beforeReset);
    QVERIFY2(peak >= 0, "没有可用频段");
    QVERIFY(beforeReset[peak] > 0.1);

    analyzer.reset();
    QVERIFY2(allLevelsZero(analyzer.levels()), "reset 后仍有残留输出");

    // reset 也清掉累积样本：再喂半窗不该立刻出频谱
    const QList<float> halfFrame = frame.mid(0, kFrameSize / 2);
    const QList<qreal> afterPartial = analyzer.process(halfFrame.constData(), halfFrame.size());
    QVERIFY2(allLevelsZero(afterPartial), "reset 没有清掉累积样本");
}

QTEST_GUILESS_MAIN(SpectrumAnalyzerTest)

#include "tst_spectrumanalyzer.moc"
