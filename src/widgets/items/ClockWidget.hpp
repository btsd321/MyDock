/**
 * @file   ClockWidget.hpp
 * @brief  时钟小部件：数字时钟 + 可选日期行，以及可无 GUI 单测的时间格式化与边界对齐函数。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的 `clock`：数字时钟 + 日期，数据来自 `QDateTime`，
 * 刷新节奏为「对齐整秒；不显示秒时对齐整分」。
 * - **纯逻辑**：`formatClockTime()` / `formatClockSuffix()` / `formatClockDate()` /
 *   `formatClockDateSample()` / `millisecondsToNextClockTick()` 是不依赖窗口的自由函数，
 *   用例可直接断言 12/24 小时制、AM/PM、整分与整秒的对齐毫秒数。
 * - **窗口**：继承 `WidgetWindow`，只覆写 `paintContent()` / `applySettings()` /
 *   `onDispose()` 与 `resizeEvent()`；字体、文本、宽度与基线在 `rebuildLayout()` /
 *   `refreshTexts()` 里算好缓存，绘制路径里只剩 `drawText()`。
 *
 * @note
 * - 定时器是链式 `ctx->setTimeout()`：每次到期后重新计算「到下一个整秒/整分还有多少毫秒」，
 *   长期运行不会累积漂移，也不是固定 1000 ms 轮询（契约 §7）。
 * - 字号变化（`rebuildLayout()`）后必须重测文本宽度，否则居中锚点还用旧字号的宽度，
 *   放大后文字会偏左甚至溢出内容区。
 * - 上下文未绑定时窗口仍会准备首帧内容，用例可以直接构造窗口取图。
 *
 * @warning `paintContent()` 每帧都会调用：不要在里面创建 `QFont` / `QFontMetrics`、
 *          格式化时间字符串、跑字号收敛循环或打日志。缓存与内容区不一致时只画占位文本，
 *          并把重建推迟到事件循环里（`scheduleLayoutRebuild()`）。
 */

#pragma once

#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QJsonObject>
#include <QRect>
#include <QString>
#include <QTime>
#include <QtGlobal>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/WidgetItemStyle.hpp"

class QPainter;
class QResizeEvent;

namespace my_dock::widgets
{
/**
 * @brief 计算到下一个刷新边界的毫秒数。
 * @param now 当前本地时间。
 * @param showSeconds true 表示对齐整秒；false 表示对齐整分。
 * @return 毫秒数，恒 ≥ 1（避免 0 延时导致忙循环）。
 * @note 纯函数。当前时间正好落在边界上（毫秒为 0）时返回整个周期，
 *       保证链式定时器永远向前推进，不会在原地空转。
 */
qint32 millisecondsToNextClockTick(const QTime& now, bool showSeconds);

/**
 * @brief 格式化时间主文本。
 * @param time 本地时间；无效时返回 `--:--`。
 * @param format24h true 走 24 小时制（`HH:mm` / `HH:mm:ss`）；false 走 12 小时制。
 * @param showSeconds 是否带秒。
 * @return 时间文本。12 小时制把 0 点显示为 `12`、13 点显示为 `01`，AM/PM 由
 *         `formatClockSuffix()` 单独提供。
 * @note 只在刷新边界或重建布局时调用，不在绘制路径里调用。
 */
QString formatClockTime(const QTime& time, bool format24h, bool showSeconds);

/**
 * @brief 取 12 小时制的 AM/PM 后缀。
 * @param time 本地时间。
 * @param format24h true 表示 24 小时制，返回空串。
 * @return `AM` / `PM`；时间无效时返回空串。
 * @note 后缀是语言无关的固定缩写，不做翻译。
 */
QString formatClockSuffix(const QTime& time, bool format24h);

/**
 * @brief 格式化日期行。
 * @param date 日期；无效时返回空串。
 * @return `yyyy-MM-dd dddd` 形式的文本，星期名取系统语言的长格式（本地化）。
 */
QString formatClockDate(const QDate& date);

/**
 * @brief 取日期行的「最宽形态」样本，用于字号自适应测量。
 * @return `yyyy-MM-dd` + 当前语言里最长的星期名。
 * @note 纯函数。不能用「今天」的星期名做样本：跨零点换到更长的星期名
 *       （例如某些语言的星期三名比星期五长很多）时字会溢出。
 */
QString formatClockDateSample();

/**
 * @brief 取用于字号自适应测量的时间样本串（最宽形态）。
 * @param showSeconds 是否带秒。
 * @return 形如 `88:88:88` 的样本；12 小时制的 `AM`/`PM` 由调用方自行拼接。
 * @note 纯函数，供 `rebuildLayout()` 与用例使用。
 */
QString clockTimeSample(bool showSeconds);

/**
 * @brief 时钟小部件窗口。
 */
class ClockWidget final : public WidgetWindow
{
    Q_OBJECT

public:
    /**
     * @brief 构造时钟小部件并绑定宿主上下文。
     * @param context 宿主上下文，生命周期必须长于本窗口（契约 §10.4）。
     */
    explicit ClockWidget(WidgetContext* context);

    /**
     * @brief 注册用工厂：返回堆上的实例窗口，所有权交给宿主。
     * @param context 宿主上下文。
     * @return 新窗口；`context` 为空时也能构造，只是不注册定时器。
     */
    static WidgetWindow* create(WidgetContext* context);

#ifdef MYDOCK_TESTING
    /**
     * @brief 缓存宽度与「按当前字体重新测量」的结果，供用例断言缩放后已重测。
     */
    struct CacheWidthsForTesting
    {
        qreal timeLineCached{0.0};    ///< 缓存的时间行总宽度（含 AM/PM 与间距）
        qreal timeLineMeasured{0.0};  ///< 用当前字体重新测量的时间行总宽度
        qreal dateLineCached{0.0};    ///< 缓存的日期行宽度
        qreal dateLineMeasured{0.0};  ///< 用当前字体重新测量的日期行宽度
        qint32 timePixelSize{0};      ///< 时间字体像素字号（诊断用）
        qint32 datePixelSize{0};      ///< 日期字体像素字号（诊断用）
        bool dateLineDrawn{false};    ///< 日期行是否真的会画（放不下时降级不画）
    };

    /**
     * @brief 取宽度缓存与重新测量的结果。
     * @return 四个宽度；缩放后 `*Cached` 必须等于 `*Measured`（否则说明缓存没跟着字号更新）。
     * @note 仅测试目标可见。
     */
    CacheWidthsForTesting cacheWidthsForTesting() const;
#endif

protected:
    /**
     * @brief 解析设置、重建文本与布局缓存，并按新的刷新周期重设定时器。
     * @param settings 已归一化的设置对象。
     */
    void applySettings(const QJsonObject& settings) override;

    /// @brief 卸载：停掉链式定时器与待执行的重建（宿主也会统一回收，这里只是不留悬空句柄）。
    void onDispose() override;

    /**
     * @brief 绘制时间与日期。
     * @param painter 已设置抗锯齿的画笔，坐标系是窗口坐标。
     * @param contentRect 内容区矩形。
     * @warning 缓存与内容区不一致时只画占位文本，不在这里重建缓存。
     */
    void paintContent(QPainter& painter, const QRect& contentRect) override;

    /**
     * @brief 尺寸变化（缩放档位切换）：重建字号与基线缓存，并按新字体重测文本宽度。
     * @param event 尺寸变化事件，交给基类先处理。
     */
    void resizeEvent(QResizeEvent* event) override;

private:
    /// @brief 按当前内容区与设置重建字体、基线与行高，然后按新字体重测文本宽度。
    void rebuildLayout();

    /**
     * @brief 按给定时刻刷新时间/日期文本，并按当前字体重测文本宽度。
     * @param now 采样到的本地时间。
     */
    void refreshTexts(const QDateTime& now);

    /**
     * @brief 按当前字体与缓存文本重测时间行/日期行宽度。
     * @note 字号变了（`rebuildLayout()`）或文本变了（`refreshTexts()`）都必须调用，
     *       否则居中锚点与溢出判断用的是旧宽度。
     */
    void measureTextWidths();

    /**
     * @brief 用当前字体计算时间行总宽度（时间 + 间距 + AM/PM）。
     * @return 总宽度；24 小时制下等于时间文本宽度。
     * @note 只在测量与用例断言时调用，绘制路径读 `m_timeLineWidth`。
     */
    qreal computeTimeLineWidth() const;

    /**
     * @brief 把缓存重建推迟到事件循环里（不阻塞当前这一帧）。
     * @note 绘制路径发现缓存与内容区不一致时调用：字号收敛循环不能在绘制里跑。
     *       已排队时重复调用无副作用；没有宿主上下文时直接同步重建（退化场景）。
     */
    void scheduleLayoutRebuild();

    /// @brief 取消已排队的重建（卸载时调用）。
    void cancelLayoutRebuild();

    /// @brief 停掉旧句柄并按新的对齐点登记下一次一次性定时器。
    void restartTimer();

    /// @brief 停止并释放当前定时器句柄。
    void stopTimer();

    /// @brief 一次性定时器到期：刷新文本、请求重绘并续上下一次。
    void onTick();

    ClockSettings m_settings;          ///< 当前设置（时间制式、是否显示秒/日期）
    WidgetTimerId m_timerId{0};        ///< 链式一次性定时器句柄，0 表示没有
    WidgetTimerId m_rebuildHandle{0};  ///< 已排队的布局重建句柄，0 表示没有
    QRect m_layoutContent;             ///< 上次重建缓存时的内容区，用于发现缓存过期
    FittedText m_timeFit;              ///< 时间主文本的字体与度量
    FittedText m_dateFit;              ///< 日期行的字体与度量
    QFont m_suffixFont;                ///< AM/PM 字体（时间字号的 45%）
    QString m_timeText;                ///< 缓存的时间文本
    QString m_suffixText;              ///< 缓存的 AM/PM 后缀，24 小时制为空
    QString m_dateText;                ///< 缓存的日期行文本，不显示日期时为空
    qreal m_timeTextWidth{0.0};        ///< 时间文本宽度（像素，当前字号）
    qreal m_suffixWidth{0.0};          ///< AM/PM 宽度（像素，当前字号）
    qreal m_dateTextWidth{0.0};        ///< 日期文本宽度（像素，当前字号）
    qreal m_timeLineWidth{0.0};        ///< 时间行总宽度（时间 + 间距 + AM/PM）
    qreal m_suffixGap{0.0};            ///< 时间与 AM/PM 的间距（像素）
    qreal m_timeBaseline{0.0};         ///< 时间行基线 y（窗口坐标）
    qreal m_dateBaseline{0.0};         ///< 日期行基线 y（窗口坐标）
    bool m_dateFits{true};             ///< 日期行在当前尺寸下是否放得下；放不下就不画
};
}  // namespace my_dock::widgets
