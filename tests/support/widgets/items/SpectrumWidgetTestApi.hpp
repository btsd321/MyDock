/**
 * @file   SpectrumWidgetTestApi.hpp
 * @brief  `widgets::items::SpectrumWidget` 的测试入口。
 *
 * @details
 * 频谱小部件依赖真实音频回环与两个定时器：用例必须能停掉真实采集、手动喂帧、手动走
 * 定时器逻辑、再读回柱状几何与频段幅度，否则结果不可重复。这些入口收在这里，
 * `SpectrumWidget.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "SpectrumWidgetTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "widgets/items/SpectrumWidget.hpp"

namespace my_dock::widgets
{
/**
 * @brief 频谱小部件的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct SpectrumWidgetTestApi
{
    /// @brief 当前缓存的柱状几何。
    static QList<QRect> bars(const SpectrumWidget& widget)
    {
        return widget.m_barRects;
    }

    /// @brief 33 ms 刷新定时器是否在跑。
    static bool frameTimerActive(const SpectrumWidget& widget)
    {
        return widget.m_frameTimerId != 0;
    }

    /// @brief 当前频段幅度。
    static QList<qreal> levels(const SpectrumWidget& widget)
    {
        return widget.m_levels;
    }

    /**
     * @brief 模拟采集线程送来一帧。
     * @param widget 目标窗口。
     * @param samples 单声道采样。
     * @param count 采样点数。
     * @note 走的是与真实回调完全相同的路径（同一把锁、同一份环形缓冲）。
     */
    static void feedFrames(SpectrumWidget& widget, const float* samples, qsizetype count)
    {
        widget.appendFrames(samples, count);
    }

    /// @brief 手动走一次 33 ms 定时器的逻辑。
    static void frameTick(SpectrumWidget& widget)
    {
        widget.onFrameTick();
    }

    /// @brief 手动走一次 250 ms 维护定时器的逻辑。
    static void maintenanceTick(SpectrumWidget& widget)
    {
        widget.onMaintenanceTick();
    }

    /// @brief 手动停掉 33 ms 定时器（模拟「已因静音停刷」的状态）。
    static void stopFrameTimer(SpectrumWidget& widget)
    {
        widget.stopFrameTimer();
    }

    /// @brief 停掉真实采集（让用例的输入完全确定，不受桌面正在播的声音影响）。
    static void stopCapture(SpectrumWidget& widget)
    {
        widget.m_loopback.stop();
    }
};
}  // namespace my_dock::widgets
