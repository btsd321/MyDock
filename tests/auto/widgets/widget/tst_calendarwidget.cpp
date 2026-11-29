/**
 * @file   tst_calendarwidget.cpp
 * @brief  日历小部件用例：月历网格/周起始/跨零点纯逻辑 + GUI 绘制与定时器生命周期。
 *
 * @details
 * 网格铺排是最容易算错的部分（跨月补位、闰年 2 月、周起始切换），因此
 * `buildCalendarMonthGrid()` 是纯函数，用例逐格断言首格、末格、行数与本月天数；
 * GUI 用例只验证「窗口能构造、能画、卸载后不残留定时器」。
 *
 * @note 纯逻辑用例不构造窗口，普通 ctest 下照常执行；GUI 用例需要 `MYDOCK_GUI_TESTS=1`。
 */

#include <QApplication>
#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QImage>
#include <QJsonObject>
#include <QList>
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
#include "widgets/items/CalendarWidget.hpp"

using my_dock::render::SkinLoader;
using my_dock::widgets::buildCalendarMonthGrid;
using my_dock::widgets::CalendarCell;
using my_dock::widgets::CalendarSettings;
using my_dock::widgets::CalendarWidget;
using my_dock::widgets::WidgetContextImpl;
using my_dock::widgets::WidgetFactory;
using my_dock::widgets::WidgetType;

namespace
{
/// 一周的列数。
constexpr qint32 kColumns = 7;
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
 * @return 上下文；日历不落盘，因此不提供数据文件。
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
 * @brief 统计属于本月（`inCurrentMonth`）的单元格数量。
 * @param cells 网格。
 * @return 本月天数。
 */
qsizetype countInMonth(const QList<CalendarCell>& cells)
{
    qsizetype count = 0;
    for (const CalendarCell& cell : cells)
    {
        if (cell.inCurrentMonth)
        {
            count += 1;
        }
    }
    return count;
}

/**
 * @brief 统计被标记为今天的单元格数量。
 * @param cells 网格。
 * @return 今天格数（正常为 1，或 0）。
 */
qsizetype countToday(const QList<CalendarCell>& cells)
{
    qsizetype count = 0;
    for (const CalendarCell& cell : cells)
    {
        if (cell.isToday)
        {
            count += 1;
        }
    }
    return count;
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
 * @return 前景像素数：标题、星期头、日期数字与今天高亮块。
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

/**
 * @brief 统计「明显偏红」的像素数。
 * @param image 待统计的图。
 * @return 红色通道比绿/蓝都高出一截的像素数。
 * @note 「今天」的高亮底色用它验证换肤后确实重新派生过。
 */
qint32 countRedPixels(const QImage& image)
{
    constexpr qint32 kDominance = 40;
    qint32 count = 0;
    for (qint32 y = 0; y < image.height(); ++y)
    {
        for (qint32 x = 0; x < image.width(); ++x)
        {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.red() > pixel.green() + kDominance && pixel.red() > pixel.blue() + kDominance)
            {
                count += 1;
            }
        }
    }
    return count;
}

/**
 * @brief 统计「明显偏蓝」的像素数。
 * @param image 待统计的图。
 * @return 蓝色通道比红/绿都高出一截的像素数。
 */
qint32 countBluePixels(const QImage& image)
{
    constexpr qint32 kDominance = 40;
    qint32 count = 0;
    for (qint32 y = 0; y < image.height(); ++y)
    {
        for (qint32 x = 0; x < image.width(); ++x)
        {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.blue() > pixel.red() + kDominance &&
                pixel.blue() > pixel.green() + kDominance)
            {
                count += 1;
            }
        }
    }
    return count;
}
}  // namespace

/**
 * @brief `CalendarWidget` 测试夹具。
 */
class CalendarWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    /// 把标准路径切到测试模式，避免污染真实配置
    void initTestCase();

    /// 周一起：首格落在周一，1 号之前的空格由上月补齐
    void buildCalendarMonthGrid_mondayStart();

    /// 周日起：首格落在周日，同一月份的行数可能不同
    void buildCalendarMonthGrid_sundayStart();

    /// 闰年 2 月 29 天、平年 2 月 28 天，且末格跨到下月
    void buildCalendarMonthGrid_handlesLeapFebruary();

    /// 网格日期连续、长度为 7 的整数倍、行数在 4–6 之间
    void buildCalendarMonthGrid_isContiguous();

    /// 只有当前月份里的今天才置位
    void buildCalendarMonthGrid_marksTodayOnlyInCurrentMonth();

    /// 非法月份返回空网格
    void buildCalendarMonthGrid_invalidMonthIsEmpty();

    /// 标题是「yyyy 年 M 月」
    void formatCalendarTitle_containsYearAndMonth();

    /// 星期头顺序随周起始切换，且恒为 7 个字
    void calendarWeekdayHeader_followsWeekStart();

    /// 跨零点刷新目标为「明天 00:00:05」
    void millisecondsToNextCalendarRefresh_targetsMidnight();

    /// 构造即绑定上下文：类型、几何、定时器与注册表
    void widget_bindsContextAndRegistersTimer();

    /// 切换周起始时先回收旧句柄再设新的
    void applySettings_restartsTimerWithoutLeak();

    /// 离屏取图不崩溃；切换周起始后网格像素确实变了
    void paint_rendersGridOffscreen();

    /// 运行期换肤后「今天」的高亮底色跟着重新派生
    void paint_todayHighlightFollowsSkinChange();

    /// 卸载后定时器被回收
    void dispose_clearsTimer();
};

void CalendarWidgetTest::initTestCase()
{
    // 测试模式会把配置目录重定向到 Qt 的测试沙箱，不污染用户的真实配置
    QStandardPaths::setTestModeEnabled(true);
}

void CalendarWidgetTest::buildCalendarMonthGrid_mondayStart()
{
    // 2026-11-01 是周日：周一起要空 6 格给 10 月，30 天铺满 6 行
    const QList<CalendarCell> cells =
        buildCalendarMonthGrid(QDate(2026, 11, 1), true, QDate(2026, 11, 20));
    QCOMPARE(cells.size(), qsizetype(42));
    QCOMPARE(cells.size() % kColumns, qsizetype(0));
    QCOMPARE(cells.first().date, QDate(2026, 10, 26));
    QCOMPARE(cells.first().date.dayOfWeek(), 1);
    QCOMPARE(countInMonth(cells), qsizetype(30));
    // 1 号落在最后一列（周日）
    QCOMPARE(cells.at(6).date, QDate(2026, 11, 1));
    QVERIFY(cells.at(6).inCurrentMonth);
}

void CalendarWidgetTest::buildCalendarMonthGrid_sundayStart()
{
    // 2026-11-01 正好是周日：周日起时首格就是 1 号，30 天只占 5 行
    const QList<CalendarCell> cells =
        buildCalendarMonthGrid(QDate(2026, 11, 1), false, QDate(2026, 11, 20));
    QCOMPARE(cells.size(), qsizetype(35));
    QCOMPARE(cells.first().date, QDate(2026, 11, 1));
    QCOMPARE(cells.first().date.dayOfWeek(), 7);
    QCOMPARE(countInMonth(cells), qsizetype(30));
}

void CalendarWidgetTest::buildCalendarMonthGrid_handlesLeapFebruary()
{
    // 2024-02-01 是周四：周一起时首格是 2024-01-29
    const QList<CalendarCell> leap =
        buildCalendarMonthGrid(QDate(2024, 2, 1), true, QDate(2024, 2, 1));
    QCOMPARE(countInMonth(leap), qsizetype(29));
    QCOMPARE(leap.first().date, QDate(2024, 1, 29));
    QCOMPARE(leap.first().date.dayOfWeek(), 1);
    QCOMPARE(leap.last().date.month(), 3);

    // 平年 2 月 28 天
    const QList<CalendarCell> normal =
        buildCalendarMonthGrid(QDate(2026, 2, 1), true, QDate(2026, 2, 1));
    QCOMPARE(countInMonth(normal), qsizetype(28));
    QCOMPARE(normal.size() % kColumns, qsizetype(0));
}

void CalendarWidgetTest::buildCalendarMonthGrid_isContiguous()
{
    const QList<CalendarCell> cells =
        buildCalendarMonthGrid(QDate(2026, 11, 1), true, QDate(2026, 11, 20));
    const qint32 rows = static_cast<qint32>(cells.size() / kColumns);
    QVERIFY2(rows >= 4 && rows <= 6, "a month grid must fit in 4 to 6 rows");
    for (qsizetype index = 0; index < cells.size(); ++index)
    {
        // 日期逐格 +1：跨月补位不能跳日，也不能重复
        QCOMPARE(cells.at(index).date, cells.first().date.addDays(index));
    }
    // 每一行的首格都落在同一个星期几
    for (qsizetype index = 0; index < cells.size(); index += kColumns)
    {
        QCOMPARE(cells.at(index).date.dayOfWeek(), cells.first().date.dayOfWeek());
    }
}

void CalendarWidgetTest::buildCalendarMonthGrid_marksTodayOnlyInCurrentMonth()
{
    const QDate today(2026, 11, 20);
    const QList<CalendarCell> cells = buildCalendarMonthGrid(QDate(2026, 11, 1), true, today);
    QCOMPARE(countToday(cells), qsizetype(1));
    for (const CalendarCell& cell : cells)
    {
        if (cell.isToday)
        {
            QCOMPARE(cell.date, today);
            QVERIFY(cell.inCurrentMonth);
        }
    }

    // 10-26 是网格首格（上月补位）：即使等于「今天」也不能高亮
    const QList<CalendarCell> edge =
        buildCalendarMonthGrid(QDate(2026, 11, 1), true, QDate(2026, 10, 26));
    QCOMPARE(countToday(edge), qsizetype(0));
}

void CalendarWidgetTest::buildCalendarMonthGrid_invalidMonthIsEmpty()
{
    QVERIFY(buildCalendarMonthGrid(QDate(), true, QDate(2026, 11, 20)).isEmpty());
}

void CalendarWidgetTest::formatCalendarTitle_containsYearAndMonth()
{
    using my_dock::widgets::formatCalendarTitle;

    QCOMPARE(formatCalendarTitle(QDate(2026, 11, 1)), QStringLiteral("2026 年 11 月"));
    QCOMPARE(formatCalendarTitle(QDate(2027, 1, 31)), QStringLiteral("2027 年 1 月"));
    QCOMPARE(formatCalendarTitle(QDate()), QString());
}

void CalendarWidgetTest::calendarWeekdayHeader_followsWeekStart()
{
    using my_dock::widgets::calendarWeekdayHeader;

    QCOMPARE(calendarWeekdayHeader(true), QStringLiteral("一二三四五六日"));
    QCOMPARE(calendarWeekdayHeader(false), QStringLiteral("日一二三四五六"));
    QCOMPARE(calendarWeekdayHeader(true).size(), qsizetype(kColumns));
    QCOMPARE(calendarWeekdayHeader(false).size(), qsizetype(kColumns));
}

void CalendarWidgetTest::millisecondsToNextCalendarRefresh_targetsMidnight()
{
    using my_dock::widgets::millisecondsToNextCalendarRefresh;

    // 23:59:00 → 明天 00:00:05 还有 65 秒
    QCOMPARE(millisecondsToNextCalendarRefresh(QDateTime(QDate(2026, 11, 20), QTime(23, 59, 0))),
             65 * 1000);
    // 正好在刷新点：下一次是明天同一时刻（整天）
    QCOMPARE(millisecondsToNextCalendarRefresh(QDateTime(QDate(2026, 11, 20), QTime(0, 0, 5))),
             24 * 60 * 60 * 1000);
    // 非法输入也给出正延时，避免 0 延时忙循环
    QVERIFY(millisecondsToNextCalendarRefresh(QDateTime()) > 0);
}

void CalendarWidgetTest::widget_bindsContextAndRegistersTimer()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Calendar, CalendarSettings{}.toJson());
    CalendarWidget widget(context.get());

    QCOMPARE(widget.widgetType(), WidgetType::Calendar);
    QCOMPARE(widget.instanceId(), QStringLiteral("w-test"));
    QCOMPARE(widget.size(), my_dock::widgets::widgetWindowSize(WidgetType::Calendar, 100));
    // 契约 §7：跨零点刷新用一次性定时器，存活句柄恒为 1
    QCOMPARE(context->activeTimerCount(), qsizetype(1));
    QVERIFY(WidgetFactory::instance().contains(WidgetType::Calendar));
}

void CalendarWidgetTest::applySettings_restartsTimerWithoutLeak()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Calendar, CalendarSettings{}.toJson());
    CalendarWidget widget(context.get());
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    // 周起始从周一切到周日：网格要重排，跨零点句柄必须先回收再设新的
    QJsonObject settings = CalendarSettings{}.toJson();
    settings.insert(QStringLiteral("weekStartsMonday"), false);
    context->setSettings(settings);
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    settings.insert(QStringLiteral("weekStartsMonday"), true);
    context->setSettings(settings);
    QCOMPARE(context->activeTimerCount(), qsizetype(1));
}

void CalendarWidgetTest::paint_rendersGridOffscreen()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Calendar, CalendarSettings{}.toJson());
    CalendarWidget widget(context.get());
    // 必须 show()：Qt 会把隐藏窗口的 resize 事件推迟到 show 时才发，而缩放档位走的正是
    // 「resize → rebuildLayout」。宿主里小部件始终可见，所以用例也按可见路径走。
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    const QImage mondayFirst = widget.grab().toImage();
    QVERIFY(!mondayFirst.isNull());
    // 取图尺寸按 devicePixelRatio 放大（宿主 150% 缩放时是 1.5 倍），只校验「覆盖整个窗口」
    QVERIFY(mondayFirst.width() >= widget.width());
    QVERIFY2(countContentPixels(mondayFirst, widget.size(), widget.contentRect(),
                                widget.backgroundColor()) > 0,
             "calendar must paint its grid inside the content area");

    // 切到周日起：网格整体右移一列，今天的位置也变了，像素必须跟着变
    QJsonObject settings = CalendarSettings{}.toJson();
    settings.insert(QStringLiteral("weekStartsMonday"), false);
    context->setSettings(settings);
    const QImage sundayFirst = widget.grab().toImage();
    QVERIFY(!sundayFirst.isNull());
    QVERIFY2(sundayFirst != mondayFirst, "repaint must reflect the new week start");

    // 缩放档位：内容区变了要重建单元格尺寸，重绘仍然不崩溃
    widget.setScalePercent(150);
    QCOMPARE(widget.size(), my_dock::widgets::widgetWindowSize(WidgetType::Calendar, 150));
    const QImage scaled = widget.grab().toImage();
    QVERIFY(!scaled.isNull());
    QVERIFY(scaled.width() >= widget.width());
    QVERIFY(countContentPixels(scaled, widget.size(), widget.contentRect(),
                               widget.backgroundColor()) > 0);
}

void CalendarWidgetTest::paint_todayHighlightFollowsSkinChange()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Calendar, CalendarSettings{}.toJson());
    CalendarWidget widget(context.get());

    // 换一套把 selection 设成纯红的皮肤：今天的高亮底色应当立即变红
    my_dock::render::SkinSpec redSkin = SkinLoader::defaultSpec();
    redSkin.colors.selection = QColor(QStringLiteral("#ff0000"));
    context->setSkin(redSkin);
    const QImage red = widget.grab().toImage();
    QVERIFY(!red.isNull());
    const qint32 redPixels = countRedPixels(red);
    QVERIFY2(redPixels > 0, "today highlight must be derived from the skin selection color");

    // 只把 selection 换成蓝（窗口尺寸不变，不会触发 resizeEvent）：
    // 如果高亮底色没在 onSkinChanged() 里重算，这里仍然是红的
    my_dock::render::SkinSpec blueSkin = SkinLoader::defaultSpec();
    blueSkin.colors.selection = QColor(QStringLiteral("#0040ff"));
    context->setSkin(blueSkin);
    const QImage blue = widget.grab().toImage();
    QVERIFY(!blue.isNull());
    QVERIFY2(countRedPixels(blue) < redPixels,
             "old highlight color must not survive a skin change");
    QVERIFY2(countBluePixels(blue) > 0, "today highlight must follow the new skin color");
}

void CalendarWidgetTest::dispose_clearsTimer()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    auto context = makeContext(WidgetType::Calendar, CalendarSettings{}.toJson());
    CalendarWidget widget(context.get());
    QCOMPARE(context->activeTimerCount(), qsizetype(1));

    widget.dispose();
    QVERIFY(widget.isDisposed());
    QCOMPARE(context->activeTimerCount(), qsizetype(0));
    QVERIFY(context->teardown());
    QCOMPARE(context->activeTimerCount(), qsizetype(0));
}

QTEST_MAIN(CalendarWidgetTest)
#include "tst_calendarwidget.moc"
