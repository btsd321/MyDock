/**
 * @file   tst_clockwidget.cpp
 * @brief  时钟小部件用例：时间格式化/边界对齐纯逻辑 + GUI 绘制、缩放重测与定时器生命周期。
 *
 * @details
 * 纯逻辑用例（格式化、12/24 小时制、整秒整分对齐、字号自适应、日期样本）不构造窗口，
 * 普通 ctest 下也照常执行；GUI 用例（构造窗口、推设置、离屏取图、缩放重测、卸载回收
 * 定时器）需要 `MYDOCK_GUI_TESTS=1`，与既有 GUI 用例的门控方式一致（见 tests/README.md）。
 *
 * 绘制断言不看「非透明像素」：基类 `paintEvent` 会先用皮肤面板色铺满整窗，这个计数恒等于
 * 窗口面积、等于什么都没断言。这里统计的是**内容区里与面板底色不同的像素**，并用一个
 * 「什么都不画」的探针窗口做负向对照（计数必须为 0）。
 *
 * @note 定时器用真实的 `WidgetContextImpl` 托管，因此「旧句柄先回收再设新的」可以直接用
 *       `activeTimerCount()` 断言；对延时本身（到下一个整分还有多少毫秒）由纯函数用例覆盖。
 */

#include <QApplication>
#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QImage>
#include <QJsonObject>
#include <QLocale>
#include <QSize>
#include <QStandardPaths>
#include <QString>
#include <QTime>
#include <QtTest>
#include <memory>

#include "render/SkinLoader.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetContextImpl.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/items/ClockWidget.hpp"
#include "widgets/items/ClockWidgetTestApi.hpp"

using my_dock::widgets::ClockWidgetTestApi;
#include "widgets/items/WidgetItemStyle.hpp"

using my_dock::render::SkinLoader;
using my_dock::widgets::ClockSettings;
using my_dock::widgets::ClockWidget;
using my_dock::widgets::FittedText;
using my_dock::widgets::WidgetContextImpl;
using my_dock::widgets::WidgetFactory;
using my_dock::widgets::WidgetType;
using my_dock::widgets::WidgetWindow;

namespace
{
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
 * @brief 造一个真实的宿主上下文。
 * @param type 实例类型。
 * @param settings 已归一化的设置。
 * @return 上下文；时钟不落盘，因此不提供数据文件（`storage()` 返回 nullptr）。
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
 * @return 前景像素数：文字、高亮块、电量条这类真正画出来的内容。
 * @note 皮肤面板铺满整窗，所以「非透明像素」计数没有意义，必须排除底色。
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

/**
 * @brief 只继承基类、`paintContent()` 什么都不画的探针窗口。
 * @note 用来给「内容像素计数」做负向对照：面板铺满但内容为空时计数必须是 0。
 */
class BlankWidget final : public WidgetWindow
{
public:
    /**
     * @brief 构造探针窗口。
     * @param context 宿主上下文。
     */
    explicit BlankWidget(my_dock::widgets::WidgetContext* context) : WidgetWindow(nullptr)
    {
        setContext(context);
    }
};
}  // namespace

/**
 * @brief `ClockWidget` 测试夹具。
 */
class ClockWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    /// 把标准路径切到测试模式，避免污染真实配置
    void initTestCase();

    /// 时间文本：24 小时制带/不带秒，12 小时制把 0 点显示成 12、13 点显示成 01
    void formatClockTime_switchesBetween24And12Hour();

    /// AM/PM 后缀在正午切换，24 小时制下为空
    void formatClockSuffix_followsNoonBoundary();

    /// 日期行是 `yyyy-MM-dd` + 系统语言的长星期名
    void formatClockDate_usesLocalizedWeekday();

    /// 日期测量样本用当前语言最长的星期名（跨零点换名不会溢出）
    void formatClockDateSample_usesWidestWeekdayName();

    /// 不显示秒时对齐整分、显示秒时对齐整秒，且延时恒为正
    void millisecondsToNextClockTick_alignsToUnit();

    /// 字号自适应：预算内收缩，预算足够时用满上限
    void fitTextToBox_shrinksIntoBudget();

    /// 构造即绑定上下文：类型、几何、定时器与注册表
    void widget_bindsContextAndRegistersTimer();

    /// 改刷新周期时先回收旧句柄再设新的，不会越积越多
    void applySettings_restartsTimerWithoutLeak();

    /// 离屏取图不崩溃，且文本变化确实反映到内容像素上
    void paint_rendersCachedTextOffscreen();

    /// 负向对照：什么都不画时内容像素计数为 0（证明计数口径有效）
    void paint_blankContentCountsNothing();

    /// 缩放后按新字体重测文本宽度，且不超出内容区
    void scale_remeasuresTextWidths();

    /// 卸载后定时器被回收
    void dispose_clearsTimer();
};

void ClockWidgetTest::initTestCase()
{
    // 测试模式会把配置目录重定向到 Qt 的测试沙箱，不污染用户的真实配置
    QStandardPaths::setTestModeEnabled(true);
}

void ClockWidgetTest::formatClockTime_switchesBetween24And12Hour()
{
    using my_dock::widgets::formatClockTime;

    // 24 小时制
    QCOMPARE(formatClockTime(QTime(9, 5, 3), true, false), QStringLiteral("09:05"));
    QCOMPARE(formatClockTime(QTime(9, 5, 3), true, true), QStringLiteral("09:05:03"));
    QCOMPARE(formatClockTime(QTime(23, 59, 59), true, true), QStringLiteral("23:59:59"));

    // 12 小时制：0 点显示 12，12 点显示 12，13 点显示 01
    QCOMPARE(formatClockTime(QTime(0, 30), false, false), QStringLiteral("12:30"));
    QCOMPARE(formatClockTime(QTime(12, 30), false, false), QStringLiteral("12:30"));
    QCOMPARE(formatClockTime(QTime(13, 5), false, false), QStringLiteral("01:05"));
    QCOMPARE(formatClockTime(QTime(23, 59, 59), false, true), QStringLiteral("11:59:59"));

    // 无效时间不抛异常，给出占位文本
    QCOMPARE(formatClockTime(QTime(), true, true), QStringLiteral("--:--"));
}

void ClockWidgetTest::formatClockSuffix_followsNoonBoundary()
{
    using my_dock::widgets::formatClockSuffix;

    QCOMPARE(formatClockSuffix(QTime(0, 0), false), QStringLiteral("AM"));
    QCOMPARE(formatClockSuffix(QTime(11, 59, 59), false), QStringLiteral("AM"));
    QCOMPARE(formatClockSuffix(QTime(12, 0), false), QStringLiteral("PM"));
    QCOMPARE(formatClockSuffix(QTime(23, 59, 59), false), QStringLiteral("PM"));
    // 24 小时制不需要后缀
    QCOMPARE(formatClockSuffix(QTime(13, 0), true), QString());
    QCOMPARE(formatClockSuffix(QTime(), false), QString());
}

void ClockWidgetTest::formatClockDate_usesLocalizedWeekday()
{
    using my_dock::widgets::formatClockDate;

    const QDate date(2026, 11, 20);
    const QString text = formatClockDate(date);
    QVERIFY2(text.startsWith(QStringLiteral("2026-11-20 ")),
             "date line must start with yyyy-MM-dd");
    QVERIFY2(text.endsWith(QLocale().standaloneDayName(date.dayOfWeek(), QLocale::LongFormat)),
             "date line must end with the localized long weekday name");
    QCOMPARE(formatClockDate(QDate()), QString());
}

void ClockWidgetTest::formatClockDateSample_usesWidestWeekdayName()
{
    using my_dock::widgets::formatClockDate;
    using my_dock::widgets::formatClockDateSample;

    const QString sample = formatClockDateSample();
    QVERIFY2(sample.startsWith(QStringLiteral("2026-11-20 ")), "sample must carry a 4-digit date");

    // 样本必须用当前语言里最长的长格式星期名
    QString widest;
    for (qint32 day = 1; day <= 7; ++day)
    {
        const QString name = QLocale().standaloneDayName(day, QLocale::LongFormat);
        if (name.size() > widest.size())
        {
            widest = name;
        }
    }
    QVERIFY2(sample.endsWith(widest), "sample must end with the widest localized weekday name");
    // 不比任意一天的真实日期行窄：跨零点换到更长的星期名也不会溢出
    QVERIFY(sample.size() >= formatClockDate(QDate(2026, 11, 20)).size());
}

void ClockWidgetTest::millisecondsToNextClockTick_alignsToUnit()
{
    using my_dock::widgets::millisecondsToNextClockTick;

    // 不显示秒：对齐到整分
    QCOMPARE(millisecondsToNextClockTick(QTime(12, 0, 0, 0), false), 60 * 1000);
    QCOMPARE(millisecondsToNextClockTick(QTime(12, 0, 59, 900), false), 100);
    QCOMPARE(millisecondsToNextClockTick(QTime(12, 59, 59, 999), false), 1);

    // 显示秒：对齐到整秒
    QCOMPARE(millisecondsToNextClockTick(QTime(12, 0, 0, 500), true), 500);
    QCOMPARE(millisecondsToNextClockTick(QTime(12, 0, 0, 0), true), 1000);
    QCOMPARE(millisecondsToNextClockTick(QTime(12, 0, 0, 999), true), 1);

    // 非法输入也要给出正延时：0 延时会退化成忙循环
    QVERIFY(millisecondsToNextClockTick(QTime(), false) > 0);
    QVERIFY(millisecondsToNextClockTick(QTime(), true) > 0);
}

void ClockWidgetTest::fitTextToBox_shrinksIntoBudget()
{
    const QFont base;
    const FittedText fitted =
        my_dock::widgets::fitTextToBox(base, QStringLiteral("88:88:88"), 48, 120.0, 40.0);
    QVERIFY(fitted.font.pixelSize() >= my_dock::widgets::kMinFittedPixelSize);
    QVERIFY(fitted.font.pixelSize() <= 48);
    // 允许半像素误差：QFontMetricsF 的宽度是浮点
    QVERIFY(fitted.width <= 120.5);
    QVERIFY(fitted.height <= 40.5);

    // 预算足够时用满上限
    const FittedText roomy =
        my_dock::widgets::fitTextToBox(base, QStringLiteral("1"), 48, 1000.0, 1000.0);
    QCOMPARE(roomy.font.pixelSize(), 48);

    // 预算小到放不下：退回保底字号而不是 0
    const FittedText squeezed =
        my_dock::widgets::fitTextToBox(base, QStringLiteral("88:88:88"), 40, 1.0, 1.0);
    QCOMPARE(squeezed.font.pixelSize(), my_dock::widgets::kMinFittedPixelSize);
}

void ClockWidgetTest::widget_bindsContextAndRegistersTimer()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Clock, ClockSettings{}.toJson());
    ClockWidget widget(context.get());

    QCOMPARE(widget.widgetType(), WidgetType::Clock);
    QCOMPARE(widget.instanceId(), QStringLiteral("w-test"));
    QCOMPARE(widget.size(), my_dock::widgets::widgetWindowSize(WidgetType::Clock, 100));
    // 契约 §7：不显示秒时用一个一次性定时器对齐整分（链式续命），存活句柄恒为 1
    QCOMPARE(context->activeTimerCount(), qsizetype(1));
    // 静态注册器必须生效，宿主才能通过 WidgetFactory 创建时钟
    QVERIFY(WidgetFactory::instance().contains(WidgetType::Clock));
}

void ClockWidgetTest::applySettings_restartsTimerWithoutLeak()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Clock, ClockSettings{}.toJson());
    ClockWidget widget(context.get());
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    // 显示秒：刷新周期从整分变整秒，旧句柄必须先被 clearTimer 掉
    QJsonObject settings = ClockSettings{}.toJson();
    settings.insert(QStringLiteral("showSeconds"), true);
    context->setSettings(settings);
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    // 再切 12 小时制（AM/PM 会改变排版宽度），句柄数仍然只能有 1 个
    settings.insert(QStringLiteral("format24h"), false);
    context->setSettings(settings);
    QCOMPARE(context->activeTimerCount(), qsizetype(1));
    QCOMPARE(widget.size(), my_dock::widgets::widgetWindowSize(WidgetType::Clock, 100));
}

void ClockWidgetTest::paint_rendersCachedTextOffscreen()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Clock, ClockSettings{}.toJson());
    ClockWidget widget(context.get());
    // 必须 show()：Qt 会把隐藏窗口的 resize 事件推迟到 show 时才发，而缩放档位走的正是
    // 「resize → rebuildLayout」。宿主里小部件始终可见，所以用例也按可见路径走。
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));
    const QImage withoutSeconds = widget.grab().toImage();
    QVERIFY(!withoutSeconds.isNull());
    // 取图尺寸按 devicePixelRatio 放大（宿主 150% 缩放时是 1.5 倍），只校验「覆盖整个窗口」
    QVERIFY(withoutSeconds.width() >= widget.width());
    const qint32 basePixels = countContentPixels(withoutSeconds, widget.size(),
                                                 widget.contentRect(), widget.backgroundColor());
    QVERIFY2(basePixels > 0, "clock must paint its time text inside the content area");

    // 打开秒后再取一张：主文本变长，内容像素必须跟着变（证明画的是缓存文本而不是空白）
    QJsonObject settings = ClockSettings{}.toJson();
    settings.insert(QStringLiteral("showSeconds"), true);
    context->setSettings(settings);
    const QImage withSeconds = widget.grab().toImage();
    QVERIFY(!withSeconds.isNull());
    QVERIFY2(withSeconds != withoutSeconds, "repaint must reflect the new time text");
    QVERIFY(countContentPixels(withSeconds, widget.size(), widget.contentRect(),
                               widget.backgroundColor()) > 0);

    // 缩放档位：内容区变了要重建字号，重绘仍然不崩溃
    widget.setScalePercent(150);
    QCOMPARE(widget.size(), my_dock::widgets::widgetWindowSize(WidgetType::Clock, 150));
    const QImage scaled = widget.grab().toImage();
    QVERIFY(!scaled.isNull());
    QVERIFY(scaled.width() >= widget.width());
    QVERIFY(countContentPixels(scaled, widget.size(), widget.contentRect(),
                               widget.backgroundColor()) > 0);
}

void ClockWidgetTest::paint_blankContentCountsNothing()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Clock, ClockSettings{}.toJson());

    // 负向对照：同一个上下文、同一块皮肤，但 paintContent() 什么都不画
    BlankWidget blank(context.get());
    const QImage blankImage = blank.grab().toImage();
    QVERIFY(!blankImage.isNull());
    QCOMPARE(
        countContentPixels(blankImage, blank.size(), blank.contentRect(), blank.backgroundColor()),
        qint32(0));

    // 正向对照：时钟在同一块皮肤上确实有内容像素
    ClockWidget widget(context.get());
    const QImage clockImage = widget.grab().toImage();
    QVERIFY(countContentPixels(clockImage, widget.size(), widget.contentRect(),
                               widget.backgroundColor()) > 0);
}

void ClockWidgetTest::scale_remeasuresTextWidths()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    // 最宽的文案组合：12 小时制 + 秒 + AM/PM + 日期行
    QJsonObject settings = ClockSettings{}.toJson();
    settings.insert(QStringLiteral("format24h"), false);
    settings.insert(QStringLiteral("showSeconds"), true);
    settings.insert(QStringLiteral("showDate"), true);
    auto context = makeContext(WidgetType::Clock, settings);
    ClockWidget widget(context.get());
    // 必须 show()：Qt 会把隐藏窗口的 resize 事件推迟到 show 时才发，而缩放档位走的正是
    // 「resize → rebuildLayout」。宿主里小部件始终可见，所以用例也按可见路径走。
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    for (const qint32 scale : {50, 75, 100, 150, 200})
    {
        widget.setScalePercent(scale);
        const auto widths = ClockWidgetTestApi::cacheWidths(widget);
        // 缩放换了字号：缓存宽度必须等于「用当前字体重新测量」的结果。
        // 修复前这里用的是上一档字号的宽度，放大后文字会偏左甚至溢出。
        QVERIFY2(qAbs(widths.timeLineCached - widths.timeLineMeasured) < 0.5,
                 "cached time-line width must match the current font metrics");
        QVERIFY2(qAbs(widths.dateLineCached - widths.dateLineMeasured) < 0.5,
                 "cached date-line width must match the current font metrics");
        // 而且真正画出来的内容不能超出内容区：
        // - 时间行是主信息，任何档位都必须放得下；
        // - 日期行在 50% 档位会撞到保底字号（kMinFittedPixelSize），此时窗口选择不画它
        //   （`dateLineDrawn == false`），所以只对「确实要画」的情况断言。
        const qreal contentWidth = static_cast<qreal>(widget.contentRect().width());
        const QString message =
            QStringLiteral(
                "scale %1: window %2x%3 content %4x%5 time %6@%8px date %7@%9px drawn=%10")
                .arg(scale)
                .arg(widget.width())
                .arg(widget.height())
                .arg(widget.contentRect().width())
                .arg(widget.contentRect().height())
                .arg(widths.timeLineCached)
                .arg(widths.dateLineCached)
                .arg(widths.timePixelSize)
                .arg(widths.datePixelSize)
                .arg(widths.dateLineDrawn);
        QVERIFY2(widths.timeLineCached <= contentWidth + 0.5, qPrintable(message));
        QVERIFY2(!widths.dateLineDrawn || widths.dateLineCached <= contentWidth + 0.5,
                 qPrintable(message));
    }
}

void ClockWidgetTest::dispose_clearsTimer()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Clock, ClockSettings{}.toJson());
    ClockWidget widget(context.get());
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    widget.dispose();
    QVERIFY(widget.isDisposed());
    // onDispose() 主动回收，宿主随后 teardown() 也不该再看到句柄
    QCOMPARE(context->activeTimerCount(), qsizetype(0));
    QVERIFY(context->teardown());
    QCOMPARE(context->activeTimerCount(), qsizetype(0));
}

QTEST_MAIN(ClockWidgetTest)
#include "tst_clockwidget.moc"
