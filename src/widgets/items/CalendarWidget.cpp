/**
 * @file   CalendarWidget.cpp
 * @brief  日历小部件的实现：月历网格铺排、周起始切换、今天高亮与跨零点刷新。
 *
 * @details
 * 网格计算与绘制严格分开：
 * - `buildCalendarMonthGrid()` 只依赖 `QDate`，把「本月 1 号落在第几列」「要补几个上月日期」
 *   「一共几行」这些容易算错的部分集中在一个纯函数里，用例可以逐格断言；
 * - `refreshGrid()` 只在设置变化、跨零点或构造时调用一次，把单元格日期、数字文本、
 *   星期头全部缓存成列表；`paintContent()` 只按索引取缓存并绘制。
 *
 * @note
 * - 「今天」只在当前月份的格子上置位：补位的上月/下月日期即使等于今天也不高亮，
 *   否则月末那几天会出现两个高亮格。
 * - 高亮底色优先取皮肤 `selection`，其次 `hover`，都没有时用主文字色降 Alpha，
 *   保证任何皮肤下「今天」都可分辨（不硬编码皮肤配色）。
 *
 * @warning 绘制路径里不要调 `QString::number()`：每格的数字文本已在缓存里。
 */
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QFontMetricsF>
#include <QJsonObject>
#include <QList>
#include <QPainter>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QResizeEvent>
#include <QString>
#include <QStringList>
#include <QTime>
#include <QtGlobal>
#include <QtMath>
#include <limits>
#include <utility>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/CalendarWidget.hpp"
#include "widgets/items/WidgetItemStyle.hpp"

namespace my_dock::widgets
{
namespace
{
/// 一周的列数（同时也是一周的天数）。
constexpr qint32 kCalendarColumns = 7;
/// 标题行占内容区高度的比例。
constexpr qreal kTitleBandShare = 0.15;
/// 星期头行占内容区高度的比例。
constexpr qreal kHeaderBandShare = 0.10;
/// 标题字号上限占标题行高度的比例。
constexpr qreal kTitleFontHeightShare = 0.80;
/// 星期头字号占星期头行高度的比例。
constexpr qreal kHeaderFontHeightShare = 0.62;
/// 日期数字字号受单元格高度限制的比例。
constexpr qreal kCellFontHeightShare = 0.42;
/// 日期数字字号受单元格宽度限制的比例。
constexpr qreal kCellFontWidthShare = 0.45;
/// 今天高亮矩形的圆角相对单元格宽度的比例。
constexpr qreal kTodayRadiusShare = 0.22;
/// 今天高亮矩形相对单元格的内缩（像素）。
constexpr qreal kTodayInset = 1.5;
/// 跨零点后的刷新偏移（毫秒）：避开零点附近系统时钟被逐步校正的瞬间。
/// 目标时刻由它推导（`QTime(0, 0).addMSecs(偏移)`），文件里不再出现第二个硬编码时刻。
constexpr qint32 kMidnightRefreshOffsetMs = 5 * 1000;
/// 皮肤没有高亮色时，「今天」底色用的主文字色 Alpha 系数。
constexpr qreal kTodayFallbackAlpha = 0.25;
/// 布局重建的排队延时（毫秒）：只要不是同一帧里跑，1 ms 足够。
constexpr qint32 kRebuildDelayMs = 1;
}  // namespace

QList<CalendarCell> buildCalendarMonthGrid(const QDate& month, bool weekStartsMonday,
                                           const QDate& today)
{
    QList<CalendarCell> cells;
    if (!month.isValid())
    {
        return cells;
    }

    const QDate firstOfMonth(month.year(), month.month(), 1);
    // Qt 的 dayOfWeek：周一 = 1 … 周日 = 7
    const qint32 weekStartDay = weekStartsMonday ? 1 : 7;
    // 本月 1 号要空出几格给上月：把 1 号挪到本周第一天
    const qint32 leadingBlanks =
        (firstOfMonth.dayOfWeek() - weekStartDay + kCalendarColumns) % kCalendarColumns;
    const qint32 daysInMonth = firstOfMonth.daysInMonth();
    const qint32 occupied = leadingBlanks + daysInMonth;
    const qint32 rows = (occupied + kCalendarColumns - 1) / kCalendarColumns;

    cells.reserve(rows * kCalendarColumns);
    QDate cursor = firstOfMonth.addDays(-leadingBlanks);
    for (qint32 index = 0; index < rows * kCalendarColumns; ++index)
    {
        CalendarCell cell;
        cell.date = cursor;
        cell.inCurrentMonth =
            (cursor.year() == firstOfMonth.year() && cursor.month() == firstOfMonth.month());
        // 只在当前月份的格子上标今天：补位日期即使等于今天也不高亮
        cell.isToday = cell.inCurrentMonth && today.isValid() && (cursor == today);
        cells.append(cell);
        cursor = cursor.addDays(1);
    }
    return cells;
}

QString formatCalendarTitle(const QDate& month)
{
    if (!month.isValid())
    {
        return QString();
    }
    return QCoreApplication::translate("my_dock::widgets", "%1 年 %2 月")
        .arg(month.year())
        .arg(month.month());
}

QString calendarWeekdayHeader(bool weekStartsMonday)
{
    // 整串作为一个翻译单元：逐字翻译再拼接会让不同语言的顺序错乱
    const QString labels = QCoreApplication::translate("my_dock::widgets", "一二三四五六日");
    if (labels.size() != kCalendarColumns)
    {
        // 翻译损坏时退回原文，至少不会画出空白的星期头
        return weekStartsMonday ? QStringLiteral("一二三四五六日")
                                : QStringLiteral("日一二三四五六");
    }
    if (weekStartsMonday)
    {
        return labels;
    }
    return labels.right(1) + labels.left(kCalendarColumns - 1);
}

qint32 millisecondsToNextCalendarRefresh(const QDateTime& now)
{
    if (!now.isValid())
    {
        return kMidnightRefreshOffsetMs;
    }

    // 目标：明天 00:00 + 刷新偏移（本地时区）。时刻由常量推导，文件里没有第二个硬编码值。
    // 用 setDate/setTime 而不是重造 QDateTime，保证沿用当前时间所带的时区与 DST 语义
    QDateTime nextRefresh = now;
    nextRefresh.setDate(now.date().addDays(1));
    nextRefresh.setTime(QTime(0, 0).addMSecs(kMidnightRefreshOffsetMs));

    const qint64 delayMs = now.msecsTo(nextRefresh);
    // 上界是 setTimeout() 的 qint32 参数：再大也只可能是「一整天」量级，截断无实际影响
    const qint64 maxDelayMs = static_cast<qint64>(std::numeric_limits<qint32>::max());
    const qint64 clamped = qBound<qint64>(static_cast<qint64>(1), delayMs, maxDelayMs);
    return static_cast<qint32>(clamped);
}

CalendarWidget::CalendarWidget(WidgetContext* context) : WidgetWindow(nullptr)
{
    setContext(context);
    setWidgetType(WidgetType::Calendar);

    if (context == nullptr)
    {
        // 没有上下文时也把首帧内容准备好，paintContent() 才不会画空白
        refreshGrid();
    }
}

WidgetWindow* CalendarWidget::create(WidgetContext* context)
{
    return new CalendarWidget(context);
}

void CalendarWidget::applySettings(const QJsonObject& settings)
{
    m_settings = CalendarSettings::fromJson(settings);
    refreshGrid();
    restartTimer();
    update();
}

void CalendarWidget::onDispose()
{
    // 宿主在 teardown() 里也会统一停表；这里主动回收，卸载后不留悬空句柄
    stopTimer();
    cancelLayoutRebuild();
}

void CalendarWidget::onSkinChanged(const render::SkinSpec& skin)
{
    // 高亮底色是从皮肤派生的：换肤/调透明度走的是 applySkin()→updateCachedColors()，
    // 不触发 resizeEvent，所以必须在这里重算，否则「今天」那块还是旧颜色
    Q_UNUSED(skin)
    m_todayColor = todayHighlightColor();
}

void CalendarWidget::resizeEvent(QResizeEvent* event)
{
    WidgetWindow::resizeEvent(event);
    // 缩放档位变化会改单元格尺寸：字体与矩形必须跟着重算（不在绘制路径里做）
    rebuildLayout();
}

void CalendarWidget::paintContent(QPainter& painter, const QRect& contentRect)
{
    const QColor primary = textColor();
    if (contentRect.isEmpty() || m_cells.isEmpty() || !primary.isValid())
    {
        return;
    }
    if (m_layoutContent != contentRect)
    {
        // 缓存过期：单元格矩形与字号收敛都不能在绘制路径里重算，先画标题占位，
        // 把重建排到事件循环里（下一帧就是精确排版）
        painter.setFont(m_titleFit.font);
        painter.setPen(primary);
        painter.drawText(contentRect, Qt::AlignCenter, m_titleText);
        scheduleLayoutRebuild();
        return;
    }
    const QColor secondary = dimmedColor(primary, kTertiaryTextAlpha);

    // 标题
    painter.setFont(m_titleFit.font);
    painter.setPen(primary);
    painter.drawText(QPointF(static_cast<qreal>(contentRect.center().x()) - m_titleFit.width / 2.0,
                             m_titleBaseline),
                     m_titleText);

    // 星期头：每列水平居中
    painter.setFont(m_headerFont);
    painter.setPen(secondary);
    for (qsizetype column = 0; column < m_weekdayWidths.size(); ++column)
    {
        const qreal centerX = static_cast<qreal>(contentRect.left()) +
                              (static_cast<qreal>(column) + 0.5) * m_cellWidth;
        painter.drawText(QPointF(centerX - m_weekdayWidths.at(column) / 2.0, m_headerBaseline),
                         m_weekdayLabels.at(column));
    }

    // 网格：今天先铺底色再写字，其余格子只写字
    const qreal radius = m_cellWidth * kTodayRadiusShare;
    for (qsizetype index = 0; index < m_cells.size(); ++index)
    {
        const CalendarCell& cell = m_cells.at(index);
        const QRectF cellRect = m_cellRects.at(index);
        if (cell.isToday && m_todayColor.isValid())
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(m_todayColor);
            painter.drawRoundedRect(
                cellRect.adjusted(kTodayInset, kTodayInset, -kTodayInset, -kTodayInset), radius,
                radius);
        }
        painter.setFont(cell.isToday ? m_todayFont : m_cellFont);
        painter.setPen(cell.inCurrentMonth ? primary : secondary);
        painter.drawText(cellRect, Qt::AlignCenter, m_dayLabels.at(index));
    }
}

void CalendarWidget::refreshGrid()
{
    m_today = QDate::currentDate();
    // 小部件展示「当前月」：跨零点进入下个月时必须整体换月（契约 §7 的跨零点刷新）
    m_month = QDate(m_today.year(), m_today.month(), 1);
    m_cells = buildCalendarMonthGrid(m_month, m_settings.weekStartsMonday, m_today);

    m_dayLabels.clear();
    m_dayLabels.reserve(m_cells.size());
    for (const CalendarCell& cell : std::as_const(m_cells))
    {
        m_dayLabels.append(QString::number(cell.date.day()));
    }

    const QString header = calendarWeekdayHeader(m_settings.weekStartsMonday);
    m_weekdayLabels.clear();
    m_weekdayLabels.reserve(kCalendarColumns);
    for (qsizetype index = 0; index < header.size(); ++index)
    {
        m_weekdayLabels.append(header.mid(index, 1));
    }

    m_titleText = formatCalendarTitle(m_month);
    rebuildLayout();
}

void CalendarWidget::rebuildLayout()
{
    const QRect content = contentRect();
    m_layoutContent = content;
    m_cellRects.clear();
    m_weekdayWidths.clear();
    if (content.isEmpty() || m_cells.isEmpty())
    {
        return;
    }

    const qreal width = static_cast<qreal>(content.width());
    const qreal height = static_cast<qreal>(content.height());

    // 标题行
    const qreal titleBand = height * kTitleBandShare;
    const qint32 maxTitlePixel =
        qMax(kMinFittedPixelSize, qRound(titleBand * kTitleFontHeightShare));
    m_titleFit = fitTextToBox(font(), m_titleText, maxTitlePixel, width, titleBand, true);
    m_titleBaseline = static_cast<qreal>(content.top()) +
                      (titleBand + m_titleFit.ascent - m_titleFit.descent) / 2.0;

    // 星期头行
    const qreal headerBand = height * kHeaderBandShare;
    m_headerFont = font();
    m_headerFont.setPixelSize(
        qMax(kMinFittedPixelSize, qRound(headerBand * kHeaderFontHeightShare)));
    const QFontMetricsF headerMetrics(m_headerFont);
    m_weekdayWidths.reserve(m_weekdayLabels.size());
    for (const QString& label : std::as_const(m_weekdayLabels))
    {
        m_weekdayWidths.append(headerMetrics.horizontalAdvance(label));
    }
    m_headerBaseline = static_cast<qreal>(content.top()) + titleBand +
                       (headerBand + headerMetrics.ascent() - headerMetrics.descent()) / 2.0;

    // 网格：行数由本月实际占用决定（4–6 行），单元格尺寸与字号一次算好
    m_gridTop = static_cast<qreal>(content.top()) + titleBand + headerBand;
    const qreal gridHeight = (static_cast<qreal>(content.top()) + height) - m_gridTop;
    const qint32 rows =
        static_cast<qint32>((m_cells.size() + kCalendarColumns - 1) / kCalendarColumns);
    m_cellWidth = width / static_cast<qreal>(kCalendarColumns);
    m_cellHeight = qMax<qreal>(1.0, gridHeight / static_cast<qreal>(qMax<qint32>(1, rows)));

    m_cellFont = font();
    m_cellFont.setPixelSize(
        qMax(kMinFittedPixelSize,
             qRound(qMin(m_cellHeight * kCellFontHeightShare, m_cellWidth * kCellFontWidthShare))));
    m_todayFont = m_cellFont;
    m_todayFont.setBold(true);

    m_cellRects.reserve(m_cells.size());
    for (qsizetype index = 0; index < m_cells.size(); ++index)
    {
        const qint32 row = static_cast<qint32>(index / kCalendarColumns);
        const qint32 column = static_cast<qint32>(index % kCalendarColumns);
        m_cellRects.append(
            QRectF(static_cast<qreal>(content.left()) + static_cast<qreal>(column) * m_cellWidth,
                   m_gridTop + static_cast<qreal>(row) * m_cellHeight, m_cellWidth, m_cellHeight));
    }

    m_todayColor = todayHighlightColor();
}

QColor CalendarWidget::todayHighlightColor() const
{
    const render::SkinColors& colors = skin().colors;
    // panelBackground 之外的两个高亮色：selection（启动台选中）优先，其次 hover（悬停）
    const QColor highlight = colors.selection.isValid() ? colors.selection : colors.hover;
    if (highlight.isValid())
    {
        return blendedColor(highlight);
    }
    // 皮肤没配高亮色：用已折算的主文字色降 Alpha，保证「今天」始终可分辨
    return dimmedColor(textColor(), kTodayFallbackAlpha);
}

void CalendarWidget::scheduleLayoutRebuild()
{
    if (m_rebuildHandle != 0)
    {
        return;  // 已经排队，不必重复登记
    }
    WidgetContext* source = context();
    if (source == nullptr || isDisposed())
    {
        // 没有宿主可以托管定时器（用例直接构造窗口）：同步重建，这条路不常见
        rebuildLayout();
        return;
    }
    const QPointer<CalendarWidget> guard(this);
    m_rebuildHandle = source->setTimeout(kRebuildDelayMs,
                                         [guard]()
                                         {
                                             if (guard.isNull())
                                             {
                                                 return;
                                             }
                                             guard->m_rebuildHandle = 0;
                                             guard->rebuildLayout();
                                             guard->update();
                                         });
}

void CalendarWidget::cancelLayoutRebuild()
{
    WidgetContext* source = context();
    if (m_rebuildHandle != 0 && source != nullptr)
    {
        source->clearTimer(m_rebuildHandle);
    }
    m_rebuildHandle = 0;
}

void CalendarWidget::restartTimer()
{
    stopTimer();
    WidgetContext* source = context();
    if (source == nullptr || isDisposed())
    {
        return;
    }

    const qint32 delay = millisecondsToNextCalendarRefresh(QDateTime::currentDateTime());
    const QPointer<CalendarWidget> guard(this);
    m_timerId = source->setTimeout(delay,
                                   [guard]()
                                   {
                                       if (guard.isNull())
                                       {
                                           return;
                                       }
                                       guard->onTick();
                                   });
}

void CalendarWidget::stopTimer()
{
    WidgetContext* source = context();
    if (m_timerId != 0 && source != nullptr)
    {
        source->clearTimer(m_timerId);
    }
    m_timerId = 0;
}

void CalendarWidget::onTick()
{
    // 一次性定时器到期后由宿主回收：先清句柄，再刷新网格并续上下一次
    m_timerId = 0;
    if (isDisposed())
    {
        return;
    }
    refreshGrid();
    update();
    restartTimer();
}
}  // namespace my_dock::widgets

namespace
{
/**
 * @brief 日历小部件的静态注册器：宿主不需要维护「有哪些小部件」的清单。
 * @note 注册发生在静态初始化期，只能存描述与函数指针，不碰 QWidget 与文件系统。
 */
const ::my_dock::widgets::WidgetRegistrar s_calendarWidgetRegistrar(
    ::my_dock::widgets::WidgetDescriptor{::my_dock::widgets::WidgetType::Calendar, false, QSize()},
    &::my_dock::widgets::CalendarWidget::create);
}  // namespace
