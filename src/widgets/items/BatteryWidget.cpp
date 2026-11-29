/**
 * @file   BatteryWidget.cpp
 * @brief  电池小部件的实现：文案映射、电量条与「30 秒 + 电源广播」双刷新。
 *
 * @details
 * 两条刷新路径共用同一个入口 `refreshDisplay()`：
 * 1. `ctx->setInterval(30s)` 的兜底轮询（契约 §7），每次重新 `queryPowerStatus()`；
 * 2. `PowerStatusWatcher::changed()`（`WM_POWERBROADCAST`），插拔电源、电量跳变、
 *    睡眠唤醒时立即刷新。
 *
 * 入口里把采样记进 `m_lastSample`，`applySettings()` 也用它重绘：两条路径因此同源，
 * 不会出现「切一下 showTime，界面被监听器里的旧缓存覆盖」。
 *
 * 文案与绘制严格分开：`buildBatteryDisplay()` 是纯函数，把 `-1` 哨兵、无电池、充电中
 * 这些分支全部映射成文本；窗口只负责把这些文本按内容区尺寸排版。因此无电池机器上
 * 既能正常显示「已接通电源」，也不会出现 0% 这种假读数。
 *
 * @note 电量条颜色全部由皮肤色派生（`mixedColor()` / `dimmedColor()`），
 *       只把语义警示色 `#e5484d` 当作强调色混进去，不硬编码皮肤配色。
 *
 * @warning 绘制路径里不要拼文案、不要构造 `QFont`：文案在 `refreshDisplay()` 里缓存；
 *          缓存过期时只画占位文案，重建由 `scheduleLayoutRebuild()` 排到事件循环里。
 */
#include <QColor>
#include <QCoreApplication>
#include <QFont>
#include <QFontMetricsF>
#include <QJsonObject>
#include <QPainter>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QResizeEvent>
#include <QString>
#include <QtGlobal>
#include <QtMath>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/BatteryWidget.hpp"
#include "widgets/items/WidgetItemStyle.hpp"
#include "win/system/PowerStatus.hpp"

namespace my_dock::widgets
{
namespace
{
/// 刷新周期（毫秒）：契约 §7 要求 30 秒兜底 + 电源广播立即刷新。
constexpr qint32 kRefreshIntervalMs = 30 * 1000;
/// 布局重建的排队延时（毫秒）：只要不是同一帧里跑，1 ms 足够。
constexpr qint32 kRebuildDelayMs = 1;
/// 无电池时状态文案的字号上限占内容区高度的比例。
constexpr qreal kSimpleFontHeightShare = 0.32;
/// 百分比区域占内容区高度的比例。
constexpr qreal kPercentBandShare = 0.52;
/// 百分比字号上限占百分比区域高度的比例。
constexpr qreal kPercentFontHeightShare = 0.85;
/// 状态行与时间行各占内容区高度的比例。
constexpr qreal kLineBandShare = 0.16;
/// 状态行/时间行字号上限占该行高度的比例。
constexpr qreal kLineFontHeightShare = 0.85;
/// 电量条高度占内容区高度的比例（且不小于 3 像素）。
constexpr qreal kBarHeightShare = 0.06;
/// 电量条宽度占内容区宽度的比例。
constexpr qreal kBarWidthShare = 0.72;
/// 电量条轨道（未填充部分）的 Alpha 系数。
constexpr qreal kBarTrackAlpha = 0.22;
/// 低电量警示色在填充色里的占比。
constexpr qreal kWarningAccentShare = 0.65;
/// 每秒的秒数。
constexpr qint32 kSecondsPerMinute = 60;
/// 每小时的分钟数。
constexpr qint32 kMinutesPerHour = 60;

/**
 * @brief 低电量警示色（语义色，不是皮肤色）。
 * @return `#e5484d`。
 * @note 固定值只表达「危险」语义，实际使用时必须先与皮肤主文字色混合再折算透明度。
 */
QColor lowBatteryAccent()
{
    return QColor(0xE5, 0x48, 0x4D);
}
}  // namespace

QString batteryStateText(const win::PowerStatusSample& sample)
{
    if (!sample.hasBattery)
    {
        // 台式机 / 读取失败：契约 §7 要求显示「已接通电源」而不是 0%
        return QCoreApplication::translate("my_dock::widgets", "已接通电源");
    }
    if (sample.charging)
    {
        return QCoreApplication::translate("my_dock::widgets", "充电中");
    }
    if (sample.acOnline)
    {
        // 有电池但接着电源且没在充电：通常是已经充满
        return QCoreApplication::translate("my_dock::widgets", "已接通电源");
    }
    return QCoreApplication::translate("my_dock::widgets", "使用电池");
}

QString formatBatteryRemaining(qint32 secondsRemaining)
{
    if (secondsRemaining < 0)
    {
        return QStringLiteral("--");
    }
    const qint32 totalMinutes = secondsRemaining / kSecondsPerMinute;
    return QStringLiteral("%1:%2")
        .arg(totalMinutes / kMinutesPerHour)
        .arg(totalMinutes % kMinutesPerHour, 2, 10, QLatin1Char('0'));
}

BatteryDisplay buildBatteryDisplay(const win::PowerStatusSample& sample, bool showTime)
{
    BatteryDisplay display;
    display.stateText = batteryStateText(sample);

    // 无电池：只显示「已接通电源」，百分比、电量条与剩余时间都不画
    if (!sample.hasBattery)
    {
        return display;
    }

    if (sample.percent >= 0)
    {
        display.showBar = true;
        display.barPercent = qBound<qint32>(0, sample.percent, 100);
        display.lowBattery = display.barPercent < kBatteryLowPercent;
        display.percentText = QStringLiteral("%1%").arg(display.barPercent);
    }
    else
    {
        // 有电池但电量未知：显示 `--`，也不画一条不知道多满的电量条
        display.percentText = QStringLiteral("--");
    }

    if (showTime)
    {
        display.timeText = formatBatteryRemaining(sample.secondsRemaining);
    }
    return display;
}

BatteryWidget::BatteryWidget(WidgetContext* context) : WidgetWindow(nullptr)
{
    // 广播与 30 秒定时器都在 applySettings() 里安装：构造函数只做准备
    connect(&m_watcher, &win::PowerStatusWatcher::changed, this, &BatteryWidget::onPowerChanged);
    // 监听器构造时已经采样过一次：把它作为「最新采样」的初值，两条刷新路径从同一份数据起步
    m_lastSample = m_watcher.status();

    setContext(context);
    setWidgetType(WidgetType::Battery);

    if (context == nullptr)
    {
        // 没有上下文时也把首帧内容准备好，paintContent() 才不会画空白
        refreshDisplay(m_lastSample);
    }
}

WidgetWindow* BatteryWidget::create(WidgetContext* context)
{
    return new BatteryWidget(context);
}

#ifdef MYDOCK_TESTING
bool BatteryWidget::isWatchingPower() const
{
    return m_watcher.isActive();
}

void BatteryWidget::applySampleForTesting(const win::PowerStatusSample& sample)
{
    // 直接走真实刷新链路：用例因此验证的就是线上路径，而不是另写一份排版
    refreshDisplay(sample);
}

BatteryDisplay BatteryWidget::displayForTesting() const
{
    return m_display;
}
#endif

void BatteryWidget::applySettings(const QJsonObject& settings)
{
    if (isDisposed())
    {
        // dispose() 到 teardown() 之间宿主仍可能推送设置：卸载后不得再装监听与定时器
        return;
    }
    m_settings = BatterySettings::fromJson(settings);
    startWatcher();
    restartTimer();
    // 用 widget 自己记录的最新采样重绘（而不是监听器里的缓存）：
    // 否则切一下 showTime，界面会被 start() 那一刻或上一条广播的旧电量覆盖
    refreshDisplay(m_lastSample);
}

void BatteryWidget::onDispose()
{
    // 先摘原生事件过滤器再停表：卸载后不该再收到电源广播
    m_watcher.stop();
    stopTimer();
    cancelLayoutRebuild();
}

void BatteryWidget::resizeEvent(QResizeEvent* event)
{
    WidgetWindow::resizeEvent(event);
    // 缩放档位变化会改内容区尺寸：字体、基线与电量条矩形都要跟着重算
    rebuildLayout();
}

void BatteryWidget::paintContent(QPainter& painter, const QRect& contentRect)
{
    const QColor primary = textColor();
    if (contentRect.isEmpty() || !primary.isValid())
    {
        return;
    }
    if (m_layoutContent != contentRect)
    {
        // 缓存过期：字号收敛与电量条重算都不在绘制路径里做。先画状态文案占位，
        // 把重建排到事件循环里（下一帧就是精确排版）
        painter.setFont(m_stateFit.font);
        painter.setPen(primary);
        painter.drawText(contentRect, Qt::AlignCenter, m_display.stateText);
        scheduleLayoutRebuild();
        return;
    }
    const QColor secondary = dimmedColor(primary, kSecondaryTextAlpha);
    const qreal centerX = static_cast<qreal>(contentRect.center().x());

    // 百分比是主信息（大字号）；无电池时它为空，只剩居中的状态文案
    if (!m_display.percentText.isEmpty())
    {
        painter.setFont(m_percentFit.font);
        painter.setPen(primary);
        painter.drawText(QPointF(centerX - m_percentFit.width / 2.0, m_percentBaseline),
                         m_display.percentText);
    }

    if (!m_display.stateText.isEmpty())
    {
        painter.setFont(m_stateFit.font);
        // 有百分比时状态是次要信息；无电池时它就是唯一的信息，用主色画
        painter.setPen(m_display.percentText.isEmpty() ? primary : secondary);
        painter.drawText(QPointF(centerX - m_stateFit.width / 2.0, m_stateBaseline),
                         m_display.stateText);
    }

    if (!m_display.timeText.isEmpty())
    {
        painter.setFont(m_timeFit.font);
        painter.setPen(secondary);
        painter.drawText(QPointF(centerX - m_timeFit.width / 2.0, m_timeBaseline),
                         m_display.timeText);
    }

    if (m_display.showBar && !m_barRect.isEmpty())
    {
        const qreal radius = m_barRect.height() / 2.0;
        painter.setPen(Qt::NoPen);
        // 轨道用主文字色降到 22%，与皮肤配色同源
        painter.setBrush(dimmedColor(primary, kBarTrackAlpha));
        painter.drawRoundedRect(m_barRect, radius, radius);

        QRectF fillRect = m_barRect;
        fillRect.setWidth(m_barRect.width() * static_cast<qreal>(m_display.barPercent) / 100.0);
        if (fillRect.width() >= 1.0)
        {
            QColor fillColor = primary;
            if (m_display.lowBattery)
            {
                // 警示色先与皮肤主文字色混合，再按皮肤透明度折算，避免固定色与皮肤色系冲突
                fillColor =
                    mixedColor(primary, blendedColor(lowBatteryAccent()), kWarningAccentShare);
            }
            painter.setBrush(fillColor);
            painter.drawRoundedRect(fillRect, radius, radius);
        }
    }
}

void BatteryWidget::rebuildLayout()
{
    const QRect content = contentRect();
    m_layoutContent = content;
    m_barRect = QRectF();
    if (content.isEmpty())
    {
        return;
    }

    const qreal width = static_cast<qreal>(content.width());
    const qreal height = static_cast<qreal>(content.height());
    const qreal centerX = static_cast<qreal>(content.center().x());

    // 无电池（台式机）：只在内容区中央画「已接通电源」，不画百分比与电量条
    if (m_display.percentText.isEmpty())
    {
        const qint32 maxPixel = qMax(kMinFittedPixelSize, qRound(height * kSimpleFontHeightShare));
        m_stateFit = fitTextToBox(font(), m_display.stateText, maxPixel, width, height);
        m_stateBaseline = static_cast<qreal>(content.top()) +
                          (height + m_stateFit.ascent - m_stateFit.descent) / 2.0;
        return;
    }

    // 有电池：百分比占上半区，状态与剩余时间各占一行，底部留一条细电量条
    const qreal percentBand = height * kPercentBandShare;
    const qint32 maxPercentPixel =
        qMax(kMinFittedPixelSize, qRound(percentBand * kPercentFontHeightShare));
    m_percentFit =
        fitTextToBox(font(), m_display.percentText, maxPercentPixel, width, percentBand, true);
    m_percentBaseline = static_cast<qreal>(content.top()) +
                        (percentBand + m_percentFit.ascent - m_percentFit.descent) / 2.0;

    const qreal lineBand = height * kLineBandShare;
    const qint32 maxLinePixel = qMax(kMinFittedPixelSize, qRound(lineBand * kLineFontHeightShare));
    const qreal stateTop = static_cast<qreal>(content.top()) + percentBand;
    m_stateFit = fitTextToBox(font(), m_display.stateText, maxLinePixel, width, lineBand);
    m_stateBaseline = stateTop + (lineBand + m_stateFit.ascent - m_stateFit.descent) / 2.0;

    if (!m_display.timeText.isEmpty())
    {
        m_timeFit = fitTextToBox(font(), m_display.timeText, maxLinePixel, width, lineBand);
        m_timeBaseline =
            stateTop + lineBand + (lineBand + m_timeFit.ascent - m_timeFit.descent) / 2.0;
    }

    if (m_display.showBar)
    {
        const qreal barHeight = qMax<qreal>(3.0, height * kBarHeightShare);
        const qreal barWidth = width * kBarWidthShare;
        // 贴着内容区底边：剩余时间与否都不会让电量条浮在半空
        const qreal barTop = static_cast<qreal>(content.top()) + height - barHeight;
        m_barRect = QRectF(centerX - barWidth / 2.0, barTop, barWidth, barHeight);
    }
}

void BatteryWidget::refreshDisplay(const win::PowerStatusSample& sample)
{
    if (isDisposed())
    {
        // 广播与定时器可能比 dispose() 晚一拍：卸载后直接丢弃
        return;
    }
    // 记录最新采样：改设置时从这里重绘，两条刷新路径因此永远同源
    m_lastSample = sample;
    m_display = buildBatteryDisplay(sample, m_settings.showTime);
    rebuildLayout();
    update();
}

void BatteryWidget::startWatcher()
{
    if (m_watcher.isActive())
    {
        return;
    }
    // 失败时 PowerStatusWatcher 自己会记警告；这里退回 30 秒轮询即可，不必重复报错
    if (m_watcher.start())
    {
        // start() 会重新采样一次：把它记成最新采样，避免首次刷新用的是构造时的旧值
        m_lastSample = m_watcher.status();
    }
}

void BatteryWidget::scheduleLayoutRebuild()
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
    const QPointer<BatteryWidget> guard(this);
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

void BatteryWidget::cancelLayoutRebuild()
{
    WidgetContext* source = context();
    if (m_rebuildHandle != 0 && source != nullptr)
    {
        source->clearTimer(m_rebuildHandle);
    }
    m_rebuildHandle = 0;
}

void BatteryWidget::restartTimer()
{
    stopTimer();
    WidgetContext* source = context();
    if (source == nullptr || isDisposed())
    {
        return;
    }

    const QPointer<BatteryWidget> guard(this);
    m_timerId = source->setInterval(kRefreshIntervalMs,
                                    [guard]()
                                    {
                                        if (guard.isNull())
                                        {
                                            return;
                                        }
                                        guard->refreshDisplay(win::queryPowerStatus());
                                    });
}

void BatteryWidget::stopTimer()
{
    WidgetContext* source = context();
    if (m_timerId != 0 && source != nullptr)
    {
        source->clearTimer(m_timerId);
    }
    m_timerId = 0;
}

void BatteryWidget::onPowerChanged(const win::PowerStatusSample& status)
{
    refreshDisplay(status);
}
}  // namespace my_dock::widgets

namespace
{
/**
 * @brief 电池小部件的静态注册器：宿主不需要维护「有哪些小部件」的清单。
 * @note 注册发生在静态初始化期，只能存描述与函数指针，不碰 QWidget 与文件系统。
 */
const ::my_dock::widgets::WidgetRegistrar s_batteryWidgetRegistrar(
    ::my_dock::widgets::WidgetDescriptor{::my_dock::widgets::WidgetType::Battery, false, QSize()},
    &::my_dock::widgets::BatteryWidget::create);
}  // namespace
