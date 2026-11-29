/**
 * @file   CalendarWidget.hpp
 * @brief  日历小部件：公历月历（今天高亮），以及可无 GUI 单测的网格与跨零点计算。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的 `calendar`：公历月历、今天高亮、跨零点刷新，
 * 设置只有 `weekStartsMonday`。
 * - **纯逻辑**：`buildCalendarMonthGrid()` 负责「7 列 × 最多 6 行」的日期铺排（含跨月补位、
 *   闰年 2 月、周起始切换），`formatCalendarTitle()` / `calendarWeekdayHeader()` 负责文案，
 *   `millisecondsToNextCalendarRefresh()` 负责跨零点对齐；四者都不依赖窗口。
 * - **窗口**：继承 `WidgetWindow`，只覆写 `paintContent()` / `applySettings()` /
 *   `onDispose()` / `onSkinChanged()` 与 `resizeEvent()`。单元格矩形、字体、星期头宽度与
 *   今天高亮底色都在绘制路径之外算好，绘制路径里只有 `drawRoundedRect()` / `drawText()`。
 *
 * @note
 * - 刷新用链式 `ctx->setTimeout()` 对齐到「下一个 00:00:05」：跨零点后 5 秒再刷新，
 *   避开系统时钟在零点附近被各服务逐步校正的那一瞬间。目标时刻由
 *   `kMidnightRefreshOffsetMs` 推导，不出现第二处硬编码。
 * - 非本月的补位日期照常画（颜色更淡），这样网格边缘不会突然缺一块。
 * - 「今天」的底色从皮肤派生，**换肤与调透明度后必须重算**（`onSkinChanged()`）：
 *   换肤走的是 `updateCachedColors()`，不会触发 `resizeEvent`。
 *
 * @warning `paintContent()` 在绘制路径里每帧调用：每格要画的数字文本已在
 *          `refreshGrid()` 里缓存成 `QStringList`，不要在里面调 `QString::number()`，
 *          也不要在缓存过期时跑到字号收敛。
 */

#pragma once

#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QStringList>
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
 * @brief 月历网格里的一个日期单元格。
 */
struct CalendarCell
{
    QDate date;                  ///< 该格对应的日期（可能属于上月或下月）
    bool inCurrentMonth{false};  ///< 是否属于当前展示的月份
    bool isToday{false};         ///< 是否今天；只在当前月份的格子上置位
};

/**
 * @brief 生成月历网格：7 列 × 最多 6 行，跨月补位。
 * @param month 要展示的月份（只取年与月，日被忽略）；无效时返回空列表。
 * @param weekStartsMonday true 表示一周从周一开始，false 表示从周日开始。
 * @param today 今天（用于置 `isToday`）；无效时不会置位。
 * @return 按行优先排列的单元格，长度恒为 7 的整数倍（4–6 行）。
 * @note 纯函数。首格是包含本月 1 号的那一周的第一天，末格补齐到整行。
 */
QList<CalendarCell> buildCalendarMonthGrid(const QDate& month, bool weekStartsMonday,
                                           const QDate& today);

/**
 * @brief 月历标题文案。
 * @param month 要展示的月份；无效时返回空串。
 * @return 形如 `2026 年 11 月` 的本地化文本。
 */
QString formatCalendarTitle(const QDate& month);

/**
 * @brief 星期头文案（7 个单字，顺序随周起始）。
 * @param weekStartsMonday true 返回 `一二三四五六日`，false 返回 `日一二三四五六`。
 * @return 7 个字符的字符串；翻译缺失时退回原文。
 * @note 整串作为一个翻译单元，避免逐字翻译后顺序错乱。
 */
QString calendarWeekdayHeader(bool weekStartsMonday);

/**
 * @brief 计算到下一次跨零点刷新的毫秒数。
 * @param now 当前本地时间。
 * @return 毫秒数，恒 ≥ 1；现在正好是刷新点时返回一整天（下一次是明天同一时刻）。
 * @note 纯函数。目标时刻是「明天 00:00 + kMidnightRefreshOffsetMs」，因此跨零点后
 *       5 秒才刷新一次。
 */
qint32 millisecondsToNextCalendarRefresh(const QDateTime& now);

/**
 * @brief 日历小部件窗口。
 */
class CalendarWidget final : public WidgetWindow
{
    Q_OBJECT

public:
    /**
     * @brief 构造日历小部件并绑定宿主上下文。
     * @param context 宿主上下文，生命周期必须长于本窗口（契约 §10.4）。
     */
    explicit CalendarWidget(WidgetContext* context);

    /**
     * @brief 注册用工厂：返回堆上的实例窗口，所有权交给宿主。
     * @param context 宿主上下文。
     * @return 新窗口；`context` 为空时也能构造。
     */
    static WidgetWindow* create(WidgetContext* context);

protected:
    /**
     * @brief 解析设置、重建网格与布局缓存，并重设跨零点定时器。
     * @param settings 已归一化的设置对象。
     */
    void applySettings(const QJsonObject& settings) override;

    /// @brief 卸载：停掉跨零点定时器与待执行的重建（宿主也会统一回收）。
    void onDispose() override;

    /**
     * @brief 绘制标题、星期头与网格。
     * @param painter 已设置抗锯齿的画笔，坐标系是窗口坐标。
     * @param contentRect 内容区矩形。
     * @warning 缓存与内容区不一致时只画标题占位，不在这里重建缓存。
     */
    void paintContent(QPainter& painter, const QRect& contentRect) override;

    /**
     * @brief 皮肤变化：重新派生「今天」的高亮底色。
     * @param skin 新皮肤；基类已经把配色折算进缓存。
     * @note 换肤不会触发 `resizeEvent`，因此高亮底色只能在这里重算，否则调透明度后
     *       高亮块还是旧颜色。
     */
    void onSkinChanged(const render::SkinSpec& skin) override;

    /**
     * @brief 尺寸变化（缩放档位切换）：重建字体、单元格矩形与星期头宽度。
     * @param event 尺寸变化事件，交给基类先处理。
     */
    void resizeEvent(QResizeEvent* event) override;

private:
    /// @brief 按今天的日期重建「当前月」网格与文案缓存，并接着重建布局。
    void refreshGrid();

    /// @brief 按当前内容区、网格与设置重建字体、单元格矩形与基线，并重算高亮底色。
    void rebuildLayout();

    /**
     * @brief 把缓存重建推迟到事件循环里（不阻塞当前这一帧）。
     * @note 绘制路径发现缓存与内容区不一致时调用；已排队时重复调用无副作用。
     */
    void scheduleLayoutRebuild();

    /// @brief 取消已排队的重建（卸载时调用）。
    void cancelLayoutRebuild();

    /// @brief 停掉旧句柄并按跨零点对齐点登记下一次一次性定时器。
    void restartTimer();

    /// @brief 停止并释放当前定时器句柄。
    void stopTimer();

    /// @brief 一次性定时器到期：跨零点后刷新网格并续上下一次。
    void onTick();

    /**
     * @brief 取「今天」的高亮底色。
     * @return 皮肤 selection，其次 hover，都没有时用主文字色降到 25%。
     * @note 三种来源都经 `blendedColor()` / 已折算的 `textColor()`，不硬编码皮肤配色。
     */
    QColor todayHighlightColor() const;

    CalendarSettings m_settings;       ///< 当前设置（周起始）
    WidgetTimerId m_timerId{0};        ///< 跨零点一次性定时器句柄，0 表示没有
    WidgetTimerId m_rebuildHandle{0};  ///< 已排队的布局重建句柄，0 表示没有
    QDate m_today;                     ///< 最近一次采样的今天
    QDate m_month;                     ///< 当前展示的月份（1 号）
    QList<CalendarCell> m_cells;       ///< 网格单元格
    QStringList m_dayLabels;           ///< 每格的日期数字文本（绘制路径直接取用）
    QStringList m_weekdayLabels;       ///< 7 个星期头单字
    QList<qreal> m_weekdayWidths;      ///< 星期头单字宽度（像素）
    QList<QRectF> m_cellRects;         ///< 每格的矩形（窗口坐标）
    QString m_titleText;               ///< 标题文案缓存
    FittedText m_titleFit;             ///< 标题字体与度量
    QFont m_headerFont;                ///< 星期头字体
    QFont m_cellFont;                  ///< 日期数字字体
    QFont m_todayFont;                 ///< 今天的日期数字字体（加粗）
    QColor m_todayColor;               ///< 今天的高亮底色（皮肤派生，换肤时重算）
    QRect m_layoutContent;             ///< 上次重建缓存时的内容区，用于发现缓存过期
    qreal m_titleBaseline{0.0};        ///< 标题基线 y（窗口坐标）
    qreal m_headerBaseline{0.0};       ///< 星期头基线 y（窗口坐标）
    qreal m_gridTop{0.0};              ///< 网格上边缘 y（窗口坐标）
    qreal m_cellWidth{0.0};            ///< 单元格宽度（像素）
    qreal m_cellHeight{0.0};           ///< 单元格高度（像素）
};
}  // namespace my_dock::widgets
