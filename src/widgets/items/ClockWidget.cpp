/**
 * @file   ClockWidget.cpp
 * @brief  时钟小部件的实现：时间/日期格式化、整秒整分对齐与自绘。
 *
 * @details
 * 刷新链路只有一条：`restartTimer()` 按「到下一个边界还有多少毫秒」登记一次性定时器，
 * 到期后 `onTick()` 刷新文本缓存并再次 `restartTimer()`。因为每次都重新按当前时间算延时，
 * 所以既不会漂移，也不会像固定 1000 ms 轮询那样在不显示秒时白白唤醒 60 倍。
 *
 * 缓存链路有两处入口，两处都必须重测文本宽度：
 * - `rebuildLayout()` —— 内容区/字号变了：重算字体、基线、间距，然后按新字体重测宽度；
 * - `refreshTexts()` —— 文本变了：换文本，然后按当前字体重测宽度。
 * 少了任何一处，居中锚点就会用错宽度（放大后文字偏左甚至溢出）。
 *
 * 绘制链路只有一次缓存读取：`paintContent()` 只做 `drawText()`；缓存与内容区不一致时
 * 只画一行占位文本，并把重建推迟到事件循环里，绝不把字号收敛循环放进绘制路径。
 *
 * @note
 * - 时间主文本按「内容区尺寸 → 字号 → 实测宽度」收敛，12 小时制 + 秒 + AM/PM 也不会溢出。
 * - 颜色全部取自 `WidgetWindow` 已折算的皮肤色（`textColor()` 与 `dimmedColor()`），
 *   不硬编码任何皮肤配色。
 *
 * @warning 不要在 `paintContent()` 里调用 `QString::arg()`、构造 `QFont` 或调用
 *          `fitTextToBox()`：那是每帧开销。
 */
#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QFontMetricsF>
#include <QJsonObject>
#include <QLocale>
#include <QPainter>
#include <QPointer>
#include <QRect>
#include <QResizeEvent>
#include <QString>
#include <QTime>
#include <QtGlobal>
#include <QtMath>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/ClockWidget.hpp"
#include "widgets/items/WidgetItemStyle.hpp"

namespace my_dock::widgets
{
namespace
{
/// 定时器最短延时（毫秒）：0 延时会退化成忙循环。
constexpr qint32 kMinTimerDelayMs = 1;
/// 布局重建的排队延时（毫秒）：只要不是同一帧里跑，1 ms 足够。
constexpr qint32 kRebuildDelayMs = 1;
/// 一秒的毫秒数。
constexpr qint32 kSecondMs = 1000;
/// 一分钟的秒数。
constexpr qint32 kSecondsPerMinute = 60;
/// 一周的天数（星期名样本要遍历它）。
constexpr qint32 kDaysPerWeek = 7;
/// Qt 里一周的第一天（周一 = 1）。
constexpr qint32 kFirstDayOfWeek = 1;
/// 显示日期时时间行占内容区高度的比例，剩余高度留给日期行。
constexpr qreal kTimeBandShareWithDate = 0.66;
/// 时间行字号上限占时间行高度的比例（留出上下呼吸空间）。
constexpr qreal kTimeFontHeightShare = 0.80;
/// 日期行字号上限占日期行高度的比例。
constexpr qreal kDateFontHeightShare = 0.55;
/// AM/PM 字号相对时间字号的比例。
constexpr qreal kSuffixFontShare = 0.45;
/// AM/PM 与时间之间的最小间距（像素）。
constexpr qreal kMinSuffixGap = 2.0;
/// AM/PM 间距相对时间字号的比例。
constexpr qreal kSuffixGapShare = 0.12;
}  // namespace

qint32 millisecondsToNextClockTick(const QTime& now, bool showSeconds)
{
    if (!now.isValid())
    {
        return kSecondMs;
    }
    if (showSeconds)
    {
        // 下一个整秒：毫秒数补满 1000 即可（正好在边界上时得到整周期，不会退成 0）
        return qMax(kMinTimerDelayMs, kSecondMs - now.msec());
    }
    // 下一个整分：先补满当前这一分钟的剩余秒，再减掉已走的毫秒
    const qint32 toNextMinute = (kSecondsPerMinute - now.second()) * kSecondMs - now.msec();
    return qMax(kMinTimerDelayMs, toNextMinute);
}

QString formatClockTime(const QTime& time, bool format24h, bool showSeconds)
{
    if (!time.isValid())
    {
        return QStringLiteral("--:--");
    }
    if (format24h)
    {
        return time.toString(showSeconds ? QStringLiteral("HH:mm:ss") : QStringLiteral("HH:mm"));
    }

    // 12 小时制：0 点显示 12，13 点显示 01（不是 13）
    const qint32 hour12 = time.hour() % 12;
    const qint32 displayHour = (hour12 == 0) ? 12 : hour12;
    QString text = QStringLiteral("%1:%2")
                       .arg(displayHour, 2, 10, QLatin1Char('0'))
                       .arg(time.minute(), 2, 10, QLatin1Char('0'));
    if (showSeconds)
    {
        text += QStringLiteral(":%1").arg(time.second(), 2, 10, QLatin1Char('0'));
    }
    return text;
}

QString formatClockSuffix(const QTime& time, bool format24h)
{
    if (format24h || !time.isValid())
    {
        return QString();
    }
    return (time.hour() < 12) ? QStringLiteral("AM") : QStringLiteral("PM");
}

QString formatClockDate(const QDate& date)
{
    if (!date.isValid())
    {
        return QString();
    }
    // 星期名用系统语言的长格式（等价于格式串里的 dddd，但能显式确认本地化来源）
    return QStringLiteral("%1 %2").arg(
        date.toString(QStringLiteral("yyyy-MM-dd")),
        QLocale().standaloneDayName(date.dayOfWeek(), QLocale::LongFormat));
}

QString formatClockDateSample()
{
    // 用「当前语言里最长的长格式星期名」当样本：跨零点换成更长的星期名也不会溢出
    QString longestName;
    for (qint32 day = kFirstDayOfWeek; day < kFirstDayOfWeek + kDaysPerWeek; ++day)
    {
        const QString name = QLocale().standaloneDayName(day, QLocale::LongFormat);
        if (name.size() > longestName.size())
        {
            longestName = name;
        }
    }
    // 日期部分只参与宽度测量：取任意合法日期，年份固定 4 位即可
    return QStringLiteral("%1 %2").arg(QDate(2026, 11, 20).toString(QStringLiteral("yyyy-MM-dd")),
                                       longestName);
}

QString clockTimeSample(bool showSeconds)
{
    return showSeconds ? QStringLiteral("88:88:88") : QStringLiteral("88:88");
}

ClockWidget::ClockWidget(WidgetContext* context) : WidgetWindow(nullptr)
{
    setContext(context);
    setWidgetType(WidgetType::Clock);

    if (context == nullptr)
    {
        // 没有上下文时（用例或宿主异常）也把首帧内容准备好，paintContent() 才不会画空白
        rebuildLayout();
        refreshTexts(QDateTime::currentDateTime());
    }
}

WidgetWindow* ClockWidget::create(WidgetContext* context)
{
    return new ClockWidget(context);
}

#ifdef MYDOCK_TESTING
ClockWidget::CacheWidthsForTesting ClockWidget::cacheWidthsForTesting() const
{
    CacheWidthsForTesting widths;
    widths.timeLineCached = m_timeLineWidth;
    widths.timeLineMeasured = computeTimeLineWidth();
    widths.dateLineCached = m_dateTextWidth;
    widths.dateLineMeasured =
        m_dateText.isEmpty() ? 0.0 : QFontMetricsF(m_dateFit.font).horizontalAdvance(m_dateText);
    widths.timePixelSize = m_timeFit.font.pixelSize();
    widths.datePixelSize = m_dateFit.font.pixelSize();
    widths.dateLineDrawn = m_dateFits && !m_dateText.isEmpty();
    return widths;
}
#endif

void ClockWidget::applySettings(const QJsonObject& settings)
{
    m_settings = ClockSettings::fromJson(settings);
    rebuildLayout();
    refreshTexts(QDateTime::currentDateTime());
    // 刷新周期随 showSeconds 变化：先回收旧句柄再按新的对齐点重设（契约 §7）
    restartTimer();
    update();
}

void ClockWidget::onDispose()
{
    // 宿主在 teardown() 里也会统一停表；这里主动回收是为了不留悬空句柄，
    // 也让「卸载后不再有任何定时器」这条不变量在用例里可断言
    stopTimer();
    cancelLayoutRebuild();
}

void ClockWidget::resizeEvent(QResizeEvent* event)
{
    WidgetWindow::resizeEvent(event);
    // 缩放档位变化会改内容区尺寸：字号、基线与文本宽度必须一起重算（不在绘制路径里做）
    rebuildLayout();
}

void ClockWidget::paintContent(QPainter& painter, const QRect& contentRect)
{
    const QColor primary = textColor();
    if (contentRect.isEmpty() || !primary.isValid())
    {
        return;
    }
    if (m_layoutContent != contentRect)
    {
        // 缓存过期（理论上 resizeEvent 已经补过，这里只是防御）：字号收敛循环是绘制路径里
        // 最贵的分支，绝不在这里跑。先画一行占位文本，把重建排到事件循环里。
        painter.setFont(m_timeFit.font);
        painter.setPen(primary);
        painter.drawText(contentRect, Qt::AlignCenter,
                         m_timeText.isEmpty() ? QStringLiteral("--:--") : m_timeText);
        scheduleLayoutRebuild();
        return;
    }
    const QColor secondary = dimmedColor(primary, kSecondaryTextAlpha);

    // 时间与 AM/PM 作为一个整体水平居中：宽度按当前字号缓存好，这里只做减法
    const bool hasSuffix = !m_suffixText.isEmpty();
    const qreal left = static_cast<qreal>(contentRect.center().x()) - m_timeLineWidth / 2.0;

    painter.setFont(m_timeFit.font);
    painter.setPen(primary);
    painter.drawText(QPointF(left, m_timeBaseline), m_timeText);

    if (hasSuffix)
    {
        painter.setFont(m_suffixFont);
        painter.setPen(secondary);
        painter.drawText(QPointF(left + m_timeTextWidth + m_suffixGap, m_timeBaseline),
                         m_suffixText);
    }

    if (m_dateFits && !m_dateText.isEmpty())
    {
        painter.setFont(m_dateFit.font);
        painter.setPen(secondary);
        painter.drawText(
            QPointF(static_cast<qreal>(contentRect.center().x()) - m_dateTextWidth / 2.0,
                    m_dateBaseline),
            m_dateText);
    }
}

void ClockWidget::rebuildLayout()
{
    const QRect content = contentRect();
    m_layoutContent = content;
    if (content.isEmpty())
    {
        return;
    }

    const qreal width = static_cast<qreal>(content.width());
    const qreal height = static_cast<qreal>(content.height());
    const bool withDate = m_settings.showDate;

    // 时间行：按高度给字号预算，再用最宽样本（含秒 + AM/PM）实测收敛
    const qreal timeBandShare = withDate ? kTimeBandShareWithDate : 1.0;
    const qreal timeBandHeight = height * timeBandShare;
    QString sample = clockTimeSample(m_settings.showSeconds);
    if (!m_settings.format24h)
    {
        sample += QStringLiteral(" PM");
    }
    const qint32 maxTimePixel =
        qMax(kMinFittedPixelSize, qRound(timeBandHeight * kTimeFontHeightShare));
    m_timeFit = fitTextToBox(font(), sample, maxTimePixel, width, timeBandHeight);

    // AM/PM 贴同一基线，用时间字号的 45%
    const qint32 suffixPixel =
        qMax(kMinFittedPixelSize, qRound(m_timeFit.font.pixelSize() * kSuffixFontShare));
    QFont suffixFont = m_timeFit.font;
    suffixFont.setPixelSize(suffixPixel);
    m_suffixFont = suffixFont;
    m_suffixGap = qMax(kMinSuffixGap, m_timeFit.font.pixelSize() * kSuffixGapShare);

    // 行内垂直居中：band 中心 + (ascent - descent) / 2
    m_timeBaseline = static_cast<qreal>(content.top()) +
                     (timeBandHeight + m_timeFit.ascent - m_timeFit.descent) / 2.0;

    if (!withDate)
    {
        // 不显示日期：日期文本与宽度归零，日期字体保持原样（不再被使用）
        m_dateText.clear();
    }
    else
    {
        const qreal dateBandTop = static_cast<qreal>(content.top()) + timeBandHeight;
        const qreal dateBandHeight = height - timeBandHeight;
        const qint32 maxDatePixel =
            qMax(kMinFittedPixelSize, qRound(dateBandHeight * kDateFontHeightShare));
        // 样本取「当前语言里最长的星期名」，跨零点换到更长的星期名也不会溢出
        m_dateFit =
            fitTextToBox(font(), formatClockDateSample(), maxDatePixel, width, dateBandHeight);
        m_dateBaseline =
            dateBandTop + (dateBandHeight + m_dateFit.ascent - m_dateFit.descent) / 2.0;
        // 极小的档位（50%）会撞到 kMinFittedPixelSize 的保底字号：这时日期行放不下，
        // 与其被窗口裁掉一半，不如不画（时间才是主信息，契约 §7）
        m_dateFits = m_dateFit.width <= width;
    }

    // 字号与间距都变了：文本宽度必须按新字体重测，否则居中锚点还用旧宽度
    measureTextWidths();
}

void ClockWidget::refreshTexts(const QDateTime& now)
{
    const QTime time = now.time();
    m_timeText = formatClockTime(time, m_settings.format24h, m_settings.showSeconds);
    m_suffixText = formatClockSuffix(time, m_settings.format24h);
    m_dateText = m_settings.showDate ? formatClockDate(now.date()) : QString();
    // 文本变了：宽度跟着重测，绘制路径里只做加减法定位
    measureTextWidths();
}

void ClockWidget::measureTextWidths()
{
    m_timeTextWidth =
        m_timeText.isEmpty() ? 0.0 : QFontMetricsF(m_timeFit.font).horizontalAdvance(m_timeText);
    m_suffixWidth =
        m_suffixText.isEmpty() ? 0.0 : QFontMetricsF(m_suffixFont).horizontalAdvance(m_suffixText);
    m_dateTextWidth =
        m_dateText.isEmpty() ? 0.0 : QFontMetricsF(m_dateFit.font).horizontalAdvance(m_dateText);
    m_timeLineWidth =
        m_timeTextWidth + (m_suffixText.isEmpty() ? 0.0 : m_suffixGap + m_suffixWidth);
}

qreal ClockWidget::computeTimeLineWidth() const
{
    const qreal timeWidth =
        m_timeText.isEmpty() ? 0.0 : QFontMetricsF(m_timeFit.font).horizontalAdvance(m_timeText);
    if (m_suffixText.isEmpty())
    {
        return timeWidth;
    }
    return timeWidth + m_suffixGap + QFontMetricsF(m_suffixFont).horizontalAdvance(m_suffixText);
}

void ClockWidget::scheduleLayoutRebuild()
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
    const QPointer<ClockWidget> guard(this);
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

void ClockWidget::cancelLayoutRebuild()
{
    WidgetContext* source = context();
    if (m_rebuildHandle != 0 && source != nullptr)
    {
        source->clearTimer(m_rebuildHandle);
    }
    m_rebuildHandle = 0;
}

void ClockWidget::restartTimer()
{
    stopTimer();
    WidgetContext* source = context();
    if (source == nullptr || isDisposed())
    {
        return;
    }

    const qint32 delay = millisecondsToNextClockTick(QTime::currentTime(), m_settings.showSeconds);
    const QPointer<ClockWidget> guard(this);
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

void ClockWidget::stopTimer()
{
    WidgetContext* source = context();
    if (m_timerId != 0 && source != nullptr)
    {
        source->clearTimer(m_timerId);
    }
    m_timerId = 0;
}

void ClockWidget::onTick()
{
    // 一次性定时器到期后由宿主回收：先清句柄，再刷新并续上下一次
    m_timerId = 0;
    if (isDisposed())
    {
        return;
    }
    refreshTexts(QDateTime::currentDateTime());
    update();
    restartTimer();
}
}  // namespace my_dock::widgets

namespace
{
/**
 * @brief 时钟小部件的静态注册器：宿主不需要维护「有哪些小部件」的清单。
 * @note 注册发生在静态初始化期，只能存描述与函数指针，不碰 QWidget 与文件系统。
 */
const ::my_dock::widgets::WidgetRegistrar s_clockWidgetRegistrar(
    ::my_dock::widgets::WidgetDescriptor{::my_dock::widgets::WidgetType::Clock, false, QSize()},
    &::my_dock::widgets::ClockWidget::create);
}  // namespace
