/**
 * @file   tst_spectrumwidget.cpp
 * @brief  `SpectrumWidget` 的用例：柱状几何与静音判定（纯函数）+ GUI 构造 / 数据流 / 卸载。
 *
 * @details
 * 分两类：
 * - **纯函数**（不需要 GUI、也不需要音频设备）：柱状几何（宽度 / 间隙 / 高度映射，
 *   含 16 / 32 / 64 段、极小窗口、幅度全 0 / 全 1）与静音判定。
 *   这些函数不碰 QWidget，普通 ctest 就能跑；
 * - **GUI 用例**：默认 `QSKIP`，需要 `MYDOCK_GUI_TESTS=1`。
 *
 * @note
 * - 用例**不**断言「一定能采到声音」：没有播放设备时 `AudioLoopback::start()` 返回 false 是
 *   正常情况（契约 §7 要求此时频谱为空且不报错）。因此数据流的用例走「不绑上下文」的
 *   窗口 + `feedFramesForTesting()`：这条路径与真实回调共用同一把锁与同一份环形缓冲，
 *   但没有真实设备参与，结果确定。
 * - 桩信号用合成正弦波：与 `tests/auto/widgets/unit/tst_spectrumanalyzer.cpp` 的做法一致。
 */

#include <QApplication>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QSize>
#include <QStandardPaths>
#include <QString>
#include <QtMath>
#include <QtTest>
#include <cmath>
#include <memory>

#include "render/SkinLoader.hpp"
#include "widgets/host/SpectrumAnalyzer.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetContextImpl.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/SpectrumWidget.hpp"
#include "widgets/items/SpectrumWidgetTestApi.hpp"

using my_dock::widgets::SpectrumWidgetTestApi;

using my_dock::render::SkinLoader;
using my_dock::widgets::computeSpectrumBars;
using my_dock::widgets::isSpectrumSilent;
using my_dock::widgets::kSpectrumSilenceHoldMs;
using my_dock::widgets::kSpectrumSilenceLevel;
using my_dock::widgets::shouldStopSpectrumRefresh;
using my_dock::widgets::SpectrumSettings;
using my_dock::widgets::SpectrumWidget;
using my_dock::widgets::WidgetContextImpl;
using my_dock::widgets::WidgetFactory;
using my_dock::widgets::WidgetType;
using my_dock::widgets::WidgetWindow;

namespace
{
/// 2π：合成正弦波用（MSVC 的 <cmath> 默认不定义 M_PI）。
constexpr qreal kTwoPi = 6.283185307179586476925286766559;

/**
 * @brief 判断本次运行是否开启 GUI 用例。
 * @return 环境变量 `MYDOCK_GUI_TESTS` 非空时返回 true。
 */
bool guiTestsEnabled()
{
    return !qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS");
}

/**
 * @brief 造一组合成正弦波采样。
 * @param frequencyHz 信号频率。
 * @param sampleRateHz 采样率。
 * @param count 采样点数。
 * @param amplitude 幅度（0–1）。
 * @return 单声道采样列表。
 */
QList<float> makeSine(qreal frequencyHz, qreal sampleRateHz, qsizetype count, float amplitude)
{
    QList<float> samples;
    samples.reserve(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        const qreal phase = kTwoPi * frequencyHz * static_cast<qreal>(index) / sampleRateHz;
        samples.append(static_cast<float>(amplitude * std::sin(phase)));
    }
    return samples;
}

/**
 * @brief 统计柱状几何里最高的柱子高度。
 * @param bars 柱状几何。
 * @return 最大高度；全为空矩形时返回 0。
 */
qint32 tallestBar(const QList<QRect>& bars)
{
    qint32 tallest = 0;
    for (const QRect& bar : bars)
    {
        tallest = qMax(tallest, bar.height());
    }
    return tallest;
}
}  // namespace

/**
 * @brief `SpectrumWidget` 测试夹具。
 */
class SpectrumWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    /// GUI 用例默认跳过；开启时把 QStandardPaths 切到测试模式
    void initTestCase();

    // ---- 纯函数：柱状几何 ----

    /// 32 段标准尺寸：槽宽 10、间隙 2、柱宽 8，底对齐
    void bars_32bands_standardArea();

    /// 16 段与 64 段按槽宽自动分配宽度
    void bars_sixteenAndSixtyFourBands();

    /// 幅度全 0 时所有柱子都是空矩形（绘制时跳过）
    void bars_allZero_areEmpty();

    /// 幅度全 1 时柱子铺满可用高度
    void bars_allOne_fillHeight();

    /// 极小窗口画不下就整排不画；零面积区域返回空列表
    void bars_tinyArea_returnsEmpty();

    /// 窗口窄但还能放下（64 段 / 64 px）：间隙退化为 0，柱宽 1
    void bars_narrowArea_dropsGap();

    /// 越界幅度夹到 0–1
    void bars_clampOutOfRangeLevels();

    // ---- 纯函数：静音判定 ----

    /// 所有频段都低于阈值才算静音；空列表视作静音
    void silent_requiresAllLevelsBelowThreshold();

    /// 静音满 2 秒且没有新的有声帧 → 停刷
    void shouldStop_afterSilenceWindow();

    /// 静音阈值作用在归一化频段幅度上：-50 dBFS 算静音、-20 dBFS 不算
    void silenceThreshold_matchesDbfsMapping();

    /// 静音窗口未满，或有任一频段高于阈值 → 继续刷新
    void shouldStop_continuesWhileSoundOrWithinWindow();

    /// 超过窗口没有收到任何帧（设备消失）→ 停刷
    void shouldStop_withoutFrames();

    // ---- GUI ----

    /// 工厂能创建本小部件，并注册了 33 ms 与维护两个定时器
    void create_registersWidgetAndStartsTimers();

    /// 送进来的正弦波能算出非零柱高（走与真实回调相同的环形缓冲路径）
    void fedFrames_produceBars();

    /// 频段数变化后柱数跟着变
    void bandsChange_resizesBars();

    /// 停刷后的恢复与停刷用同一判据：小声不唤醒、有声唤醒（不会两秒闪一次）
    void resumeGate_usesBandLevels();

    /// 没有音频设备时也能离屏绘制（空态不崩溃）
    void paint_emptyStateDoesNotCrash();

    /// onDispose() 之后定时器全部回收、采集停止
    void dispose_releasesTimersAndCapture();
};

void SpectrumWidgetTest::initTestCase()
{
    if (guiTestsEnabled())
    {
        QStandardPaths::setTestModeEnabled(true);
    }
}

void SpectrumWidgetTest::bars_32bands_standardArea()
{
    const QRect area(0, 0, 320, 120);
    QList<qreal> levels;
    for (qint32 index = 0; index < 32; ++index)
    {
        levels.append(0.5);
    }

    const QList<QRect> bars = computeSpectrumBars(area, levels, 2);
    QCOMPARE(bars.size(), 32);
    for (qint32 index = 0; index < 32; ++index)
    {
        const QRect& bar = bars.at(index);
        // 槽宽 = 320 / 32 = 10，间隙 2 → 柱宽 8
        QCOMPARE(bar.width(), 8);
        QCOMPARE(bar.height(), 60);
        QCOMPARE(bar.left(), index * 10);
        // 底对齐：柱底就是区域底边
        QCOMPARE(bar.bottom(), area.bottom());
        QCOMPARE(bar.top(), area.bottom() - 60 + 1);
    }
}

void SpectrumWidgetTest::bars_sixteenAndSixtyFourBands()
{
    const QRect area(0, 0, 320, 100);

    QList<qreal> sixteen;
    for (qint32 index = 0; index < 16; ++index)
    {
        sixteen.append(1.0);
    }
    const QList<QRect> wide = computeSpectrumBars(area, sixteen, 2);
    QCOMPARE(wide.size(), 16);
    QCOMPARE(wide.at(0).width(), 18);  // 320 / 16 = 20，减去 2 px 间隙
    QCOMPARE(wide.at(15).left(), 15 * 20);

    QList<qreal> sixtyFour;
    for (qint32 index = 0; index < 64; ++index)
    {
        sixtyFour.append(1.0);
    }
    const QList<QRect> dense = computeSpectrumBars(area, sixtyFour, 2);
    QCOMPARE(dense.size(), 64);
    QCOMPARE(dense.at(0).width(), 3);  // 320 / 64 = 5，减去 2 px 间隙
    QCOMPARE(dense.at(63).left(), 63 * 5);
    QCOMPARE(tallestBar(dense), area.height());
}

void SpectrumWidgetTest::bars_allZero_areEmpty()
{
    const QRect area(0, 0, 320, 120);
    QList<qreal> levels;
    for (qint32 index = 0; index < 32; ++index)
    {
        levels.append(0.0);
    }

    const QList<QRect> bars = computeSpectrumBars(area, levels, 2);
    QCOMPARE(bars.size(), 32);
    for (const QRect& bar : bars)
    {
        QVERIFY2(bar.isEmpty(), "zero level must produce an empty rect");
    }
    QCOMPARE(tallestBar(bars), 0);
}

void SpectrumWidgetTest::bars_allOne_fillHeight()
{
    const QRect area(5, 10, 320, 120);
    QList<qreal> levels;
    for (qint32 index = 0; index < 32; ++index)
    {
        levels.append(1.0);
    }

    const QList<QRect> bars = computeSpectrumBars(area, levels, 2);
    QCOMPARE(bars.size(), 32);
    for (const QRect& bar : bars)
    {
        QCOMPARE(bar.height(), area.height());
        QCOMPARE(bar.top(), area.top());
        QCOMPARE(bar.bottom(), area.bottom());
    }
}

void SpectrumWidgetTest::bars_tinyArea_returnsEmpty()
{
    QList<qreal> levels;
    for (qint32 index = 0; index < 64; ++index)
    {
        levels.append(0.5);
    }

    // 64 px 宽放不下 64 段 × (1 px 柱 + 2 px 间隙)：整排不画
    QVERIFY(computeSpectrumBars(QRect(0, 0, 32, 40), levels, 2).isEmpty());
    // 零面积区域
    QVERIFY(computeSpectrumBars(QRect(0, 0, 0, 40), levels, 2).isEmpty());
    QVERIFY(computeSpectrumBars(QRect(0, 0, 320, 0), levels, 2).isEmpty());
    // 没有频段
    QVERIFY(computeSpectrumBars(QRect(0, 0, 320, 40), QList<qreal>{}, 2).isEmpty());
}

void SpectrumWidgetTest::bars_narrowArea_dropsGap()
{
    const QRect area(0, 0, 64, 40);
    QList<qreal> levels;
    for (qint32 index = 0; index < 64; ++index)
    {
        levels.append(0.5);
    }

    const QList<QRect> bars = computeSpectrumBars(area, levels, 2);
    QCOMPARE(bars.size(), 64);
    // 槽宽 1 px：间隙只能退化为 0，柱宽 1 px
    QCOMPARE(bars.at(0).width(), 1);
    QCOMPARE(bars.at(63).left(), 63);
    QCOMPARE(bars.at(63).right(), area.right());
    QCOMPARE(tallestBar(bars), 20);
}

void SpectrumWidgetTest::bars_clampOutOfRangeLevels()
{
    const QRect area(0, 0, 20, 100);
    QList<qreal> levels;
    levels.append(-2.0);
    levels.append(3.0);

    const QList<QRect> bars = computeSpectrumBars(area, levels, 0);
    QCOMPARE(bars.size(), 2);
    QVERIFY(bars.at(0).isEmpty());
    QCOMPARE(bars.at(1).height(), area.height());
}

void SpectrumWidgetTest::silent_requiresAllLevelsBelowThreshold()
{
    QVERIFY(isSpectrumSilent(QList<qreal>{}, kSpectrumSilenceLevel));
    QVERIFY(isSpectrumSilent(QList<qreal>{0.0, 0.001, 0.019}, kSpectrumSilenceLevel));
    QVERIFY2(!isSpectrumSilent(QList<qreal>{0.0, 0.5}, kSpectrumSilenceLevel),
             "a loud band must keep the widget awake");
    // 阈值本身就算「有声」：边界不吞掉刚好到阈值的帧
    QVERIFY(!isSpectrumSilent(QList<qreal>{kSpectrumSilenceLevel}, kSpectrumSilenceLevel));
}

void SpectrumWidgetTest::shouldStop_afterSilenceWindow()
{
    const QList<qreal> silentLevels{0.0, 0.0, 0.0};
    const qint64 hold = kSpectrumSilenceHoldMs;

    // 最后一次有声在 1 秒前：窗口没满，继续刷新
    QVERIFY(
        !shouldStopSpectrumRefresh(5000, 4000, 4990, silentLevels, kSpectrumSilenceLevel, hold));
    // 最后一次有声在 2.1 秒前，且一直有帧（设备正常，只是静音）→ 停刷
    QVERIFY(shouldStopSpectrumRefresh(5000, 2900, 4990, silentLevels, kSpectrumSilenceLevel, hold));
}

void SpectrumWidgetTest::silenceThreshold_matchesDbfsMapping()
{
    // 阈值 kSpectrumSilenceLevel 作用在**归一化频段幅度**上（满幅正弦 ≈ 1.0），
    // 0.02 ≈ -34 dBFS。用真实分析器锁住刻度：口径一改，这条用例就会失败。
    my_dock::widgets::SpectrumAnalyzer analyzer;
    const qreal sampleRate = my_dock::widgets::kSpectrumDefaultSampleRate;

    // 幅度 0.0032 ≈ -50 dBFS：必须算静音，否则小音量的素材永远停不下来
    const QList<float> quiet =
        makeSine(440.0, sampleRate, my_dock::widgets::kSpectrumFftSize, 0.0032F);
    const QList<qreal> quietLevels = analyzer.process(quiet.constData(), quiet.size());
    QCOMPARE(quietLevels.size(), static_cast<qsizetype>(analyzer.bands()));
    QVERIFY2(isSpectrumSilent(quietLevels, kSpectrumSilenceLevel),
             "-50 dBFS must count as silence");

    // 幅度 0.1 ≈ -20 dBFS：必须算有声，否则恢复探测永远醒不过来
    const QList<float> loud = makeSine(440.0, sampleRate, my_dock::widgets::kSpectrumFftSize, 0.1F);
    const QList<qreal> loudLevels = analyzer.process(loud.constData(), loud.size());
    QVERIFY2(!isSpectrumSilent(loudLevels, kSpectrumSilenceLevel), "-20 dBFS must count as sound");

    // 两档之间的分界就在阈值本身：恰好等于阈值即「有声」，避免边界抖动
    QVERIFY(isSpectrumSilent(QList<qreal>{kSpectrumSilenceLevel * 0.5}, kSpectrumSilenceLevel));
    QVERIFY(!isSpectrumSilent(QList<qreal>{kSpectrumSilenceLevel}, kSpectrumSilenceLevel));
}

void SpectrumWidgetTest::shouldStop_continuesWhileSoundOrWithinWindow()
{
    const qint64 hold = kSpectrumSilenceHoldMs;

    // 有频段高于阈值：无论多久没停，都得继续刷新
    const QList<qreal> loudLevels{0.0, 0.4, 0.0};
    QVERIFY(
        !shouldStopSpectrumRefresh(60000, 1000, 59990, loudLevels, kSpectrumSilenceLevel, hold));

    // 刚停下来的那一下（有声时间很新）也不该立刻停
    const QList<qreal> silentLevels{0.0, 0.0};
    QVERIFY(!shouldStopSpectrumRefresh(1000, 900, 990, silentLevels, kSpectrumSilenceLevel, hold));
}

void SpectrumWidgetTest::shouldStop_withoutFrames()
{
    const qint64 hold = kSpectrumSilenceHoldMs;
    const QList<qreal> loudLevels{0.5, 0.5};

    // 设备被拔掉：2 秒没有帧，即使最后几帧是响的也必须停（频谱只能画空）
    QVERIFY(shouldStopSpectrumRefresh(10000, 9990, 7000, loudLevels, kSpectrumSilenceLevel, hold));
    // 帧刚到：继续
    QVERIFY(!shouldStopSpectrumRefresh(10000, 9990, 9990, loudLevels, kSpectrumSilenceLevel, hold));
}

void SpectrumWidgetTest::create_registersWidgetAndStartsTimers()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    QVERIFY2(WidgetFactory::instance().contains(WidgetType::Spectrum),
             "SpectrumWidget must register itself at static init");

    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-spectrum");
    options.type = WidgetType::Spectrum;
    options.settings = SpectrumSettings{}.toJson();
    options.skin = SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    std::unique_ptr<WidgetWindow> window(
        WidgetFactory::instance().create(WidgetType::Spectrum, &context));
    QVERIFY(window != nullptr);
    QCOMPARE(window->widgetType(), WidgetType::Spectrum);
    QCOMPARE(window->size(), my_dock::widgets::widgetWindowSize(WidgetType::Spectrum, 100));

    // 33 ms 刷新定时器 + 250 ms 维护定时器
    QCOMPARE(context.activeTimerCount(), 2);
    auto* spectrum = dynamic_cast<SpectrumWidget*>(window.get());
    QVERIFY(spectrum != nullptr);
    QVERIFY(SpectrumWidgetTestApi::frameTimerActive(*spectrum));

    window->dispose();
    QCOMPARE(context.activeTimerCount(), 0);
}

void SpectrumWidgetTest::fedFrames_produceBars()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    // 不绑上下文：这条用例只验证「环形缓冲 → FFT → 柱状几何」这段数据流，
    // 不引入真实音频设备，结果确定
    auto* widget = new SpectrumWidget(nullptr);
    std::unique_ptr<WidgetWindow> window(widget);
    QCOMPARE(SpectrumWidgetTestApi::bars(*widget).size(), 32);
    QCOMPARE(tallestBar(SpectrumWidgetTestApi::bars(*widget)), 0);

    const QList<float> sine = makeSine(440.0, 48000.0, 1024, 0.8F);
    SpectrumWidgetTestApi::feedFrames(*widget, sine.constData(), sine.size());
    SpectrumWidgetTestApi::frameTick(*widget);

    const QList<QRect> bars = SpectrumWidgetTestApi::bars(*widget);
    QCOMPARE(bars.size(), 32);
    QVERIFY2(tallestBar(bars) > 0, "a 440 Hz sine must raise at least one bar");
    QVERIFY2(!isSpectrumSilent(SpectrumWidgetTestApi::levels(*widget), kSpectrumSilenceLevel),
             "fed audio must not be treated as silence");

    // 再喂一段静音：柱高必须降下来（指数平滑会让它逐帧衰减）
    QList<float> silence;
    for (qsizetype index = 0; index < 1024; ++index)
    {
        silence.append(0.0F);
    }
    for (qint32 frame = 0; frame < 8; ++frame)
    {
        SpectrumWidgetTestApi::feedFrames(*widget, silence.constData(), silence.size());
        SpectrumWidgetTestApi::frameTick(*widget);
    }
    QVERIFY2(tallestBar(SpectrumWidgetTestApi::bars(*widget)) < tallestBar(bars),
             "bars must decay after the audio stops");
}

void SpectrumWidgetTest::bandsChange_resizesBars()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-spectrum");
    options.type = WidgetType::Spectrum;
    SpectrumSettings settings;
    settings.bands = 16;
    options.settings = settings.toJson();
    options.skin = SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SpectrumWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);
    QCOMPARE(SpectrumWidgetTestApi::bars(*widget).size(), 16);

    context.setSettings(SpectrumSettings{}.toJson());  // 默认 32 段
    QCOMPARE(SpectrumWidgetTestApi::bars(*widget).size(), 32);

    // 越界值由设置归一化 / 分析器夹到 16–64，不会抛异常
    SpectrumSettings huge;
    huge.bands = 4096;
    context.setSettings(huge.toJson());
    QCOMPARE(SpectrumWidgetTestApi::bars(*widget).size(), 64);
}

void SpectrumWidgetTest::resumeGate_usesBandLevels()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-spectrum");
    options.type = WidgetType::Spectrum;
    options.settings = SpectrumSettings{}.toJson();
    options.skin = SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SpectrumWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);
    // 断开真实采集：这条用例只验证「停刷后怎么恢复」，需要输入完全确定
    SpectrumWidgetTestApi::stopCapture(*widget);
    SpectrumWidgetTestApi::stopFrameTimer(*widget);
    QVERIFY(!SpectrumWidgetTestApi::frameTimerActive(*widget));

    // 一块够放满一窗的合成采样（大于 1024，保证环形缓冲里最新的一窗全是它）
    const qsizetype blockSize = 2048;

    // -50 dBFS（幅度 0.0032）：旧实现用块峰值 1/1024 ≈ -60 dBFS 判「有声」，
    // 会在「停刷」与「两秒窗口」之间来回闪；现在恢复与停刷同一判据，必须保持停刷
    const QList<float> quiet = makeSine(440.0, 48000.0, blockSize, 0.0032F);
    SpectrumWidgetTestApi::feedFrames(*widget, quiet.constData(), quiet.size());
    SpectrumWidgetTestApi::maintenanceTick(*widget);
    QVERIFY2(!SpectrumWidgetTestApi::frameTimerActive(*widget),
             "a -50 dBFS signal must not wake the 33 ms timer");
    QVERIFY(isSpectrumSilent(SpectrumWidgetTestApi::levels(*widget), kSpectrumSilenceLevel));

    // 真有声（幅度 0.5）时，维护定时器必须把 33 ms 定时器拉回来
    const QList<float> loud = makeSine(440.0, 48000.0, blockSize, 0.5F);
    SpectrumWidgetTestApi::feedFrames(*widget, loud.constData(), loud.size());
    SpectrumWidgetTestApi::maintenanceTick(*widget);
    QVERIFY2(SpectrumWidgetTestApi::frameTimerActive(*widget),
             "audible content must resume the refresh timer");
    QVERIFY(!isSpectrumSilent(SpectrumWidgetTestApi::levels(*widget), kSpectrumSilenceLevel));

    // 恢复后柱状几何也刷新过（不会停在空态）
    QVERIFY(tallestBar(SpectrumWidgetTestApi::bars(*widget)) > 0);
}

void SpectrumWidgetTest::paint_emptyStateDoesNotCrash()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-spectrum");
    options.type = WidgetType::Spectrum;
    options.settings = SpectrumSettings{}.toJson();
    options.skin = SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SpectrumWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);
    // 没有音频设备时是空态；有设备时可能有柱。两种情况都只要求「画得出来、不崩溃」。
    // grab() 返回的是物理像素位图（带 devicePixelRatio），窗口尺寸是逻辑像素，
    // 150% 缩放的桌面上两者差一个像素比，必须换算后再比较（同 LaunchPadWindow_test）
    const QPixmap frame = widget->grab();
    QVERIFY(!frame.isNull());
    const QSizeF logical = frame.deviceIndependentSize();
    QCOMPARE(qRound(logical.width()), widget->width());
    QCOMPARE(qRound(logical.height()), widget->height());

    widget->setScalePercent(200);
    QVERIFY(!widget->grab().isNull());
    QCOMPARE(SpectrumWidgetTestApi::bars(*widget).size(), 32);
}

void SpectrumWidgetTest::dispose_releasesTimersAndCapture()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-spectrum");
    options.type = WidgetType::Spectrum;
    options.settings = SpectrumSettings{}.toJson();
    options.skin = SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SpectrumWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);
    QCOMPARE(context.activeTimerCount(), 2);

    widget->dispose();
    QVERIFY(!SpectrumWidgetTestApi::frameTimerActive(*widget));
    QCOMPARE(context.activeTimerCount(), 0);
    // 卸载后柱状几何清空（不残留最后一帧）
    QCOMPARE(tallestBar(SpectrumWidgetTestApi::bars(*widget)), 0);

    // 重复 dispose 无副作用
    widget->dispose();
    QCOMPARE(context.activeTimerCount(), 0);
}

QTEST_MAIN(SpectrumWidgetTest)
#include "tst_spectrumwidget.moc"
