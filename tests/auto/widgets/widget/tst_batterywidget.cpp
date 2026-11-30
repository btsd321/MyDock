/**
 * @file   tst_batterywidget.cpp
 * @brief  电池小部件用例：哨兵值映射与文案纯逻辑 + GUI 绘制、监听与定时器生命周期。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的边界全部用构造输入覆盖，**不依赖宿主是否真有电池**：
 * `mapSystemPowerStatus()` 接受 `SYSTEM_POWER_STATUS` 的镜像结构（`SystemPowerStatus`），
 * 因此 `hasBattery == false`、`percent == -1`、`secondsRemaining == -1`、充电中恒为 -1
 * 这些分支都能在本机（有电池的笔记本或没电池的台式机）上确定性断言。
 *
 * @note 纯逻辑用例不构造窗口，普通 ctest 下照常执行；GUI 用例需要 `MYDOCK_GUI_TESTS=1`。
 */

#include <QApplication>
#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QStandardPaths>
#include <QString>
#include <QtTest>
#include <memory>

#include "render/SkinLoader.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetContextImpl.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/items/BatteryWidget.hpp"
#include "widgets/items/BatteryWidgetTestApi.hpp"

using my_dock::widgets::BatteryWidgetTestApi;
#include "win/system/PowerStatus.hpp"

using my_dock::render::SkinLoader;
using my_dock::widgets::BatteryDisplay;
using my_dock::widgets::BatterySettings;
using my_dock::widgets::BatteryWidget;
using my_dock::widgets::WidgetContextImpl;
using my_dock::widgets::WidgetFactory;
using my_dock::widgets::WidgetType;
using my_dock::win::mapSystemPowerStatus;
using my_dock::win::PowerStatusSample;
using my_dock::win::SystemPowerStatus;

namespace
{
/// `BatteryFlag` 的「电量充足」位。
constexpr quint8 kFlagHigh = 1;
/// `BatteryFlag` 的「正在充电」位。
constexpr quint8 kFlagCharging = 8;
/// `BatteryFlag` 的「无系统电池」位。
constexpr quint8 kFlagNoBattery = 128;
/// `BatteryLifePercent` 的未知哨兵值。
constexpr quint8 kPercentUnknown = 255;
/// `BatteryLifeTime` 的未知哨兵值。
constexpr quint32 kSecondsUnknown = 0xFFFFFFFF;
/// `ACLineStatus`：未接通。
constexpr quint8 kAcOffline = 0;
/// `ACLineStatus`：已接通。
constexpr quint8 kAcOnline = 1;
/// 颜色比较容差：QImage 的预乘/反预乘与抗锯齿会带来 1–2 的量化误差。
constexpr qint32 kColorTolerance = 8;

/**
 * @brief GUI 用例门控：与既有 GUI 用例一致，需要 MYDOCK_GUI_TESTS。
 * @return 环境变量非空时返回 true。
 */
bool guiTestsEnabled()
{
    return !qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS");
}

/**
 * @brief 造一个 `GetSystemPowerStatus` 的镜像输入。
 * @param acLineStatus `ACLineStatus` 原始值。
 * @param batteryFlag `BatteryFlag` 原始值（可叠加充电位）。
 * @param percent `BatteryLifePercent` 原始值（255 表示未知）。
 * @param secondsRemaining `BatteryLifeTime` 原始值（0xFFFFFFFF 表示未知）。
 * @return 可直接交给 `mapSystemPowerStatus()` 的输入。
 */
SystemPowerStatus makeRawStatus(quint8 acLineStatus, quint8 batteryFlag, quint8 percent,
                                quint32 secondsRemaining)
{
    SystemPowerStatus status;
    status.acLineStatus = acLineStatus;
    status.batteryFlag = batteryFlag;
    status.batteryLifePercent = percent;
    status.batteryLifeTime = secondsRemaining;
    return status;
}

/**
 * @brief 造一个真实的宿主上下文。
 * @param type 实例类型。
 * @param settings 已归一化的设置。
 * @return 上下文；电池不落盘，因此不提供数据文件。
 */
std::unique_ptr<WidgetContextImpl> makeContext(WidgetType type, const QJsonObject& settings)
{
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-test");
    options.type = type;
    options.settings = settings;
    options.skin = SkinLoader::defaultSpec();
    return std::make_unique<WidgetContextImpl>(options);
}

/**
 * @brief 判断两个颜色是否算同一个像素。
 * @param left 实际像素色。
 * @param right 参考色。
 * @return 各通道（含 Alpha）差值都在容差内返回 true。
 */
bool isSameColor(const QColor& left, const QColor& right)
{
    return qAbs(left.red() - right.red()) <= kColorTolerance &&
           qAbs(left.green() - right.green()) <= kColorTolerance &&
           qAbs(left.blue() - right.blue()) <= kColorTolerance &&
           qAbs(left.alpha() - right.alpha()) <= kColorTolerance;
}

/**
 * @brief 统计内容区里「与面板底色不同」的像素数。
 * @param image 离屏取到的图（可能按 devicePixelRatio 放大）。
 * @param widgetSize 窗口逻辑尺寸，用于把内容区换算到图像坐标。
 * @param contentRect 窗口坐标系里的内容区。
 * @param background 面板底色（`WidgetWindow::backgroundColor()`）；无效色按全透明处理。
 * @return 前景像素数：百分比、状态文案、剩余时间与电量条。
 * @note 皮肤面板铺满整窗，所以「非透明像素」计数恒等于窗口面积，必须排除底色才有意义。
 */
qint32 countContentPixels(const QImage& image, const QSize& widgetSize, const QRect& contentRect,
                          const QColor& background)
{
    if (image.isNull() || widgetSize.isEmpty() || contentRect.isEmpty())
    {
        return 0;
    }
    const qreal scaleX = static_cast<qreal>(image.width()) / static_cast<qreal>(widgetSize.width());
    const qreal scaleY =
        static_cast<qreal>(image.height()) / static_cast<qreal>(widgetSize.height());
    const qint32 left = qMax(0, qRound(static_cast<qreal>(contentRect.left()) * scaleX));
    const qint32 top = qMax(0, qRound(static_cast<qreal>(contentRect.top()) * scaleY));
    const qint32 right =
        qMin(image.width() - 1, qRound(static_cast<qreal>(contentRect.right() + 1) * scaleX) - 1);
    const qint32 bottom =
        qMin(image.height() - 1, qRound(static_cast<qreal>(contentRect.bottom() + 1) * scaleY) - 1);
    const QColor reference = background.isValid() ? background : QColor(0, 0, 0, 0);

    qint32 count = 0;
    for (qint32 y = top; y <= bottom; ++y)
    {
        for (qint32 x = left; x <= right; ++x)
        {
            if (!isSameColor(image.pixelColor(x, y), reference))
            {
                count += 1;
            }
        }
    }
    return count;
}
}  // namespace

/**
 * @brief `BatteryWidget` 测试夹具。
 */
class BatteryWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    /// 把标准路径切到测试模式，避免污染真实配置
    void initTestCase();

    /// 无电池（台式机）：只显示「已接通电源」，不出现 0%
    void buildBatteryDisplay_noBatteryShowsAcOnly();

    /// 有电池但电量未知：显示 `--`，也不画电量条
    void buildBatteryDisplay_unknownPercentShowsDashes();

    /// 充电中恒无剩余时间（`secondsRemaining` 被映射成 -1）
    void buildBatteryDisplay_chargingHasNoRemainingTime();

    /// 放电中显示 `h:mm` 剩余时间
    void buildBatteryDisplay_dischargingShowsRemainingTime();

    /// 有电池且已充满：状态为「已接通电源」，电量 100%
    void buildBatteryDisplay_acOnlineFullBattery();

    /// 低电量阈值边界：0 与 19 报警、20 与 100 不报警
    void buildBatteryDisplay_lowBatteryBoundary();

    /// `showTime` 关闭时没有剩余时间文案
    void buildBatteryDisplay_showTimeDisabled();

    /// 状态文案优先级：无电池 → 充电中 → 已接通电源 → 使用电池
    void batteryStateText_followsPriority();

    /// `h:mm` 格式化的边界（负值、不足一分钟、整小时、上界）
    void formatBatteryRemaining_formatsHoursAndMinutes();

    /// 构造即绑定上下文：类型、几何、30 秒定时器与注册表
    void widget_registersTimerAndWatchesPower();

    /// 改设置时先回收旧句柄再设新的
    void applySettings_restartsTimerWithoutLeak();

    /// 离屏取图不崩溃（无电池与有电池的机器都要能画）
    void paint_rendersDisplayOffscreen();

    /// 注入采样后「有电池」的排版（百分比/状态/剩余时间/电量条）确实画出来了
    void paint_rendersBatteryLayoutWhenSampleInjected();

    /// 改设置时必须沿用最新采样，不能被监听器里的旧缓存覆盖
    void applySettings_keepsLatestSample();

    /// 卸载之后到达的设置不得再装监听器或定时器
    void dispose_ignoresLaterSettings();

    /// 卸载后电源监听与定时器都停下
    void dispose_stopsWatcherAndTimer();
};

void BatteryWidgetTest::initTestCase()
{
    // 测试模式会把配置目录重定向到 Qt 的测试沙箱，不污染用户的真实配置
    QStandardPaths::setTestModeEnabled(true);
}

void BatteryWidgetTest::buildBatteryDisplay_noBatteryShowsAcOnly()
{
    // 默认镜像就是「全字段未知」：无电池 + 接通交流电
    const PowerStatusSample sample = mapSystemPowerStatus(SystemPowerStatus{});
    QVERIFY(!sample.hasBattery);

    const BatteryDisplay display = my_dock::widgets::buildBatteryDisplay(sample, true);
    QCOMPARE(display.stateText, QCoreApplication::translate("my_dock::widgets", "已接通电源"));
    // 关键：不能出现 0% 这种假读数，也不画一条不知道多满的电量条
    QVERIFY(display.percentText.isEmpty());
    QVERIFY(!display.showBar);
    QVERIFY(display.timeText.isEmpty());
    QVERIFY(!display.lowBattery);

    // 显式带「无电池」位的输入同样如此
    const PowerStatusSample flagged = mapSystemPowerStatus(
        makeRawStatus(kAcOnline, kFlagNoBattery, kPercentUnknown, kSecondsUnknown));
    const BatteryDisplay flaggedDisplay = my_dock::widgets::buildBatteryDisplay(flagged, true);
    QVERIFY(flaggedDisplay.percentText.isEmpty());
    QVERIFY(!flaggedDisplay.showBar);
}

void BatteryWidgetTest::buildBatteryDisplay_unknownPercentShowsDashes()
{
    // 有电池（电量充足位）但百分比未知，且在用电池
    const PowerStatusSample sample = mapSystemPowerStatus(
        makeRawStatus(kAcOffline, kFlagHigh, kPercentUnknown, kSecondsUnknown));
    QVERIFY(sample.hasBattery);
    QCOMPARE(sample.percent, -1);

    const BatteryDisplay display = my_dock::widgets::buildBatteryDisplay(sample, true);
    QCOMPARE(display.percentText, QStringLiteral("--"));
    QVERIFY(!display.showBar);
    QCOMPARE(display.stateText, QCoreApplication::translate("my_dock::widgets", "使用电池"));
    // 剩余时间同样未知
    QCOMPARE(display.timeText, QStringLiteral("--"));
}

void BatteryWidgetTest::buildBatteryDisplay_chargingHasNoRemainingTime()
{
    // 充电位 + 电量充足位：剩余时间被映射成 -1（契约 §7：充电中恒为 -1）
    const PowerStatusSample sample = mapSystemPowerStatus(
        makeRawStatus(kAcOnline, static_cast<quint8>(kFlagHigh | kFlagCharging), 55, 3600));
    QVERIFY(sample.charging);
    QCOMPARE(sample.secondsRemaining, -1);

    const BatteryDisplay display = my_dock::widgets::buildBatteryDisplay(sample, true);
    QCOMPARE(display.percentText, QStringLiteral("55%"));
    QVERIFY(display.showBar);
    QCOMPARE(display.barPercent, 55);
    QCOMPARE(display.stateText, QCoreApplication::translate("my_dock::widgets", "充电中"));
    QCOMPARE(display.timeText, QStringLiteral("--"));
}

void BatteryWidgetTest::buildBatteryDisplay_dischargingShowsRemainingTime()
{
    const PowerStatusSample sample =
        mapSystemPowerStatus(makeRawStatus(kAcOffline, kFlagHigh, 42, 5400));
    QCOMPARE(sample.secondsRemaining, 5400);

    const BatteryDisplay display = my_dock::widgets::buildBatteryDisplay(sample, true);
    QCOMPARE(display.percentText, QStringLiteral("42%"));
    QCOMPARE(display.stateText, QCoreApplication::translate("my_dock::widgets", "使用电池"));
    QCOMPARE(display.timeText, QStringLiteral("1:30"));
}

void BatteryWidgetTest::buildBatteryDisplay_acOnlineFullBattery()
{
    const PowerStatusSample sample =
        mapSystemPowerStatus(makeRawStatus(kAcOnline, kFlagHigh, 100, 0));
    QVERIFY(!sample.charging);
    QCOMPARE(sample.percent, 100);

    const BatteryDisplay display = my_dock::widgets::buildBatteryDisplay(sample, true);
    QCOMPARE(display.percentText, QStringLiteral("100%"));
    QCOMPARE(display.stateText, QCoreApplication::translate("my_dock::widgets", "已接通电源"));
    QVERIFY(!display.lowBattery);
    // 剩余时间为 0 时按未知处理（契约：0 与哨兵值都不可信）
    QCOMPARE(display.timeText, QStringLiteral("--"));
}

void BatteryWidgetTest::buildBatteryDisplay_lowBatteryBoundary()
{
    const auto displayFor = [](quint8 percent)
    {
        return my_dock::widgets::buildBatteryDisplay(
            mapSystemPowerStatus(makeRawStatus(kAcOffline, kFlagHigh, percent, 1200)), true);
    };

    QCOMPARE(displayFor(0).percentText, QStringLiteral("0%"));
    QVERIFY(displayFor(0).lowBattery);
    QVERIFY(displayFor(0).showBar);
    QVERIFY(displayFor(my_dock::widgets::kBatteryLowPercent - 1).lowBattery);
    QVERIFY(!displayFor(my_dock::widgets::kBatteryLowPercent).lowBattery);
    QVERIFY(!displayFor(100).lowBattery);
    QCOMPARE(displayFor(100).barPercent, 100);
}

void BatteryWidgetTest::buildBatteryDisplay_showTimeDisabled()
{
    const PowerStatusSample sample =
        mapSystemPowerStatus(makeRawStatus(kAcOffline, kFlagHigh, 42, 5400));
    const BatteryDisplay display = my_dock::widgets::buildBatteryDisplay(sample, false);
    QVERIFY(display.timeText.isEmpty());
    // 其余信息不受 showTime 影响
    QCOMPARE(display.percentText, QStringLiteral("42%"));
    QCOMPARE(display.stateText, QCoreApplication::translate("my_dock::widgets", "使用电池"));
}

void BatteryWidgetTest::batteryStateText_followsPriority()
{
    // 无电池优先于一切
    const PowerStatusSample noBattery = mapSystemPowerStatus(SystemPowerStatus{});
    QCOMPARE(my_dock::widgets::batteryStateText(noBattery),
             QCoreApplication::translate("my_dock::widgets", "已接通电源"));

    // 充电中优先于「已接通电源」
    const PowerStatusSample charging = mapSystemPowerStatus(
        makeRawStatus(kAcOnline, static_cast<quint8>(kFlagHigh | kFlagCharging), 50, 600));
    QCOMPARE(my_dock::widgets::batteryStateText(charging),
             QCoreApplication::translate("my_dock::widgets", "充电中"));

    // 接着电源但没充电（充满）
    const PowerStatusSample full =
        mapSystemPowerStatus(makeRawStatus(kAcOnline, kFlagHigh, 100, kSecondsUnknown));
    QCOMPARE(my_dock::widgets::batteryStateText(full),
             QCoreApplication::translate("my_dock::widgets", "已接通电源"));

    // 拔掉电源
    const PowerStatusSample discharging =
        mapSystemPowerStatus(makeRawStatus(kAcOffline, kFlagHigh, 80, 3600));
    QCOMPARE(my_dock::widgets::batteryStateText(discharging),
             QCoreApplication::translate("my_dock::widgets", "使用电池"));
}

void BatteryWidgetTest::formatBatteryRemaining_formatsHoursAndMinutes()
{
    using my_dock::widgets::formatBatteryRemaining;

    QCOMPARE(formatBatteryRemaining(-1), QStringLiteral("--"));
    QCOMPARE(formatBatteryRemaining(0), QStringLiteral("0:00"));
    QCOMPARE(formatBatteryRemaining(59), QStringLiteral("0:00"));
    QCOMPARE(formatBatteryRemaining(60), QStringLiteral("0:01"));
    QCOMPARE(formatBatteryRemaining(3600), QStringLiteral("1:00"));
    QCOMPARE(formatBatteryRemaining(5400), QStringLiteral("1:30"));
    QCOMPARE(formatBatteryRemaining(86399), QStringLiteral("23:59"));
}

void BatteryWidgetTest::widget_registersTimerAndWatchesPower()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Battery, BatterySettings{}.toJson());
    BatteryWidget widget(context.get());

    QCOMPARE(widget.widgetType(), WidgetType::Battery);
    QCOMPARE(widget.instanceId(), QStringLiteral("w-test"));
    QCOMPARE(widget.size(), my_dock::widgets::widgetWindowSize(WidgetType::Battery, 100));
    // 契约 §7：30 秒兜底定时器（周期定时器，存活句柄恒为 1）
    QCOMPARE(context->activeTimerCount(), qsizetype(1));
    // 电源广播监听已安装（无 QCoreApplication 时才会失败，用例里一定有）
    QVERIFY2(BatteryWidgetTestApi::isWatchingPower(widget),
             "battery must listen to WM_POWERBROADCAST");
    QVERIFY(WidgetFactory::instance().contains(WidgetType::Battery));
}

void BatteryWidgetTest::applySettings_restartsTimerWithoutLeak()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Battery, BatterySettings{}.toJson());
    BatteryWidget widget(context.get());
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    // 关掉剩余时间：文案要重排，定时器必须「先回收再设」，不能越积越多
    QJsonObject settings = BatterySettings{}.toJson();
    settings.insert(QStringLiteral("showTime"), false);
    context->setSettings(settings);
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    settings.insert(QStringLiteral("showTime"), true);
    context->setSettings(settings);
    QCOMPARE(context->activeTimerCount(), qsizetype(1));
    // 重复应用设置不应重复安装监听器
    QVERIFY(BatteryWidgetTestApi::isWatchingPower(widget));
}

void BatteryWidgetTest::paint_rendersDisplayOffscreen()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Battery, BatterySettings{}.toJson());
    BatteryWidget widget(context.get());
    // 必须 show()：Qt 会把隐藏窗口的 resize 事件推迟到 show 时才发，而缩放档位走的正是
    // 「resize → rebuildLayout」。宿主里小部件始终可见，所以用例也按可见路径走。
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    const QImage first = widget.grab().toImage();
    QVERIFY(!first.isNull());
    // 取图尺寸按 devicePixelRatio 放大（宿主 150% 缩放时是 1.5 倍），只校验「覆盖整个窗口」
    QVERIFY(first.width() >= widget.width());
    QVERIFY2(countContentPixels(first, widget.size(), widget.contentRect(),
                                widget.backgroundColor()) > 0,
             "battery must paint its text inside the content area");

    // 切换 showTime 与缩放档位后重绘不崩溃（有没有电池都要能画）
    QJsonObject settings = BatterySettings{}.toJson();
    settings.insert(QStringLiteral("showTime"), false);
    context->setSettings(settings);
    QVERIFY(!widget.grab().toImage().isNull());

    widget.setScalePercent(150);
    QCOMPARE(widget.size(), my_dock::widgets::widgetWindowSize(WidgetType::Battery, 150));
    const QImage scaled = widget.grab().toImage();
    QVERIFY(!scaled.isNull());
    QVERIFY(scaled.width() >= widget.width());
    QVERIFY(countContentPixels(scaled, widget.size(), widget.contentRect(),
                               widget.backgroundColor()) > 0);
}

void BatteryWidgetTest::paint_rendersBatteryLayoutWhenSampleInjected()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Battery, BatterySettings{}.toJson());
    BatteryWidget widget(context.get());
    const QImage noBattery = widget.grab().toImage();
    QVERIFY(!noBattery.isNull());

    // 放电中 42%、剩余 1:30：百分比、状态、剩余时间、电量条四条信息同时出现
    BatteryWidgetTestApi::applySample(
        widget, mapSystemPowerStatus(makeRawStatus(kAcOffline, kFlagHigh, 42, 5400)));
    const QImage discharging = widget.grab().toImage();
    QVERIFY(!discharging.isNull());
    QVERIFY2(discharging != noBattery, "injected sample must change the painted layout");
    QVERIFY(countContentPixels(discharging, widget.size(), widget.contentRect(),
                               widget.backgroundColor()) > 0);

    // 低电量 8%：既换状态文案也换电量条颜色
    BatteryWidgetTestApi::applySample(
        widget, mapSystemPowerStatus(makeRawStatus(kAcOffline, kFlagHigh, 8, 1200)));
    const QImage lowBattery = widget.grab().toImage();
    QVERIFY2(lowBattery != discharging, "low battery must change text and bar color");

    // 充电中：状态变「充电中」，剩余时间变成 `--`
    BatteryWidgetTestApi::applySample(
        widget, mapSystemPowerStatus(makeRawStatus(
                    kAcOnline, static_cast<quint8>(kFlagHigh | kFlagCharging), 55, 3600)));
    QVERIFY(widget.grab().toImage() != lowBattery);
}

void BatteryWidgetTest::applySettings_keepsLatestSample()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Battery, BatterySettings{}.toJson());
    BatteryWidget widget(context.get());

    // 注入一条「放电中、42%、剩余 1:30」的采样（本机可能根本没电池）
    BatteryWidgetTestApi::applySample(
        widget, mapSystemPowerStatus(makeRawStatus(kAcOffline, kFlagHigh, 42, 5400)));
    QCOMPARE(BatteryWidgetTestApi::display(widget).percentText, QStringLiteral("42%"));
    QCOMPARE(BatteryWidgetTestApi::display(widget).timeText, QStringLiteral("1:30"));

    // 改设置：必须沿用刚注入的采样，而不是被监听器里那份旧缓存（start() 那一刻 / 上一条广播）覆盖
    QJsonObject settings = BatterySettings{}.toJson();
    settings.insert(QStringLiteral("showTime"), false);
    context->setSettings(settings);
    QCOMPARE(BatteryWidgetTestApi::display(widget).percentText, QStringLiteral("42%"));
    QCOMPARE(BatteryWidgetTestApi::display(widget).stateText,
             QCoreApplication::translate("my_dock::widgets", "使用电池"));
    QVERIFY(BatteryWidgetTestApi::display(widget).timeText.isEmpty());

    // 再打开剩余时间：仍然按同一份采样算出 `1:30`
    settings.insert(QStringLiteral("showTime"), true);
    context->setSettings(settings);
    QCOMPARE(BatteryWidgetTestApi::display(widget).percentText, QStringLiteral("42%"));
    QCOMPARE(BatteryWidgetTestApi::display(widget).timeText, QStringLiteral("1:30"));
}

void BatteryWidgetTest::dispose_ignoresLaterSettings()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Battery, BatterySettings{}.toJson());
    BatteryWidget widget(context.get());
    QCOMPARE(context->activeTimerCount(), qsizetype(1));
    QVERIFY(BatteryWidgetTestApi::isWatchingPower(widget));

    widget.dispose();
    QVERIFY(widget.isDisposed());
    QCOMPARE(context->activeTimerCount(), qsizetype(0));
    QVERIFY(!BatteryWidgetTestApi::isWatchingPower(widget));

    // dispose() 到 teardown() 之间宿主仍可能推送设置：不得把监听器与定时器重新装上
    QJsonObject settings = BatterySettings{}.toJson();
    settings.insert(QStringLiteral("showTime"), false);
    context->setSettings(settings);
    QCOMPARE(context->activeTimerCount(), qsizetype(0));
    QVERIFY2(!BatteryWidgetTestApi::isWatchingPower(widget),
             "a disposed widget must not reinstall the power watcher");
}

void BatteryWidgetTest::dispose_stopsWatcherAndTimer()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Battery, BatterySettings{}.toJson());
    BatteryWidget widget(context.get());
    QVERIFY(BatteryWidgetTestApi::isWatchingPower(widget));
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    widget.dispose();
    QVERIFY(widget.isDisposed());
    // 卸载后既不该再收到电源广播，也不该残留定时器
    QVERIFY(!BatteryWidgetTestApi::isWatchingPower(widget));
    QCOMPARE(context->activeTimerCount(), qsizetype(0));
    QVERIFY(context->teardown());
    QCOMPARE(context->activeTimerCount(), qsizetype(0));
}

QTEST_MAIN(BatteryWidgetTest)
#include "tst_batterywidget.moc"
