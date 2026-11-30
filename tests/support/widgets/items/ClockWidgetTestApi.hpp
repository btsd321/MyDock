/**
 * @file   ClockWidgetTestApi.hpp
 * @brief  `widgets::items::ClockWidget` 的测试入口。
 *
 * @details
 * 时钟窗口缓存了时间行 / 日期行的宽度，缩放后必须按新字号重测。用例要同时看到「缓存值」
 * 与「按当前字体重新测量的值」才能判断缓存有没有跟着更新；这份观察入口收在这里，
 * `ClockWidget.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "ClockWidgetTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "widgets/items/ClockWidget.hpp"

namespace my_dock::widgets
{
/**
 * @brief 时钟窗口的测试入口。
 */
struct ClockWidgetTestApi
{
    /**
     * @brief 宽度缓存与「按当前字体重新测量」的结果。
     */
    struct Widths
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
     * @param widget 目标窗口。
     * @return 缓存宽度与重新测量宽度；缩放后 `*Cached` 必须等于 `*Measured`
     *         （否则说明缓存没跟着字号更新）。
     */
    static Widths cacheWidths(const ClockWidget& widget)
    {
        Widths widths;
        widths.timeLineCached = widget.m_timeLineWidth;
        widths.timeLineMeasured = widget.computeTimeLineWidth();
        widths.dateLineCached = widget.m_dateTextWidth;
        widths.dateLineMeasured = widget.m_dateText.isEmpty()
                                      ? 0.0
                                      : QFontMetricsF(widget.m_dateFit.font)
                                            .horizontalAdvance(widget.m_dateText);
        widths.timePixelSize = widget.m_timeFit.font.pixelSize();
        widths.datePixelSize = widget.m_dateFit.font.pixelSize();
        widths.dateLineDrawn = widget.m_dateFits && !widget.m_dateText.isEmpty();
        return widths;
    }
};
}  // namespace my_dock::widgets
