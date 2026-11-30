/**
 * @file   BatteryWidgetTestApi.hpp
 * @brief  `widgets::items::BatteryWidget` 的测试入口。
 *
 * @details
 * 电池小部件在没电池的机器上没法验证排版，也不能让用例依赖真实电源广播；因此需要
 * 「注入一次采样」「读文案缓存」「看是否还在监听广播」三个入口。它们收在这里，
 * `BatteryWidget.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "BatteryWidgetTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "widgets/items/BatteryWidget.hpp"

namespace my_dock::widgets
{
/**
 * @brief 电池小部件的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct BatteryWidgetTestApi
{
    /// @brief 是否正在监听 `WM_POWERBROADCAST`（用例断言卸载后已停止）。
    static bool isWatchingPower(const BatteryWidget& widget)
    {
        return widget.m_watcher.isActive();
    }

    /**
     * @brief 注入一次电源采样，走与真实采样完全相同的刷新链路。
     * @param widget 目标窗口。
     * @param sample 采样；有电池的排版（百分比、状态、剩余时间、电量条）因此能在没有电池的
     *               机器上被用例与截图验证。
     * @note 不影响真实采样，下一次定时器或广播会覆盖它。
     */
    static void applySample(BatteryWidget& widget, const win::PowerStatusSample& sample)
    {
        widget.refreshDisplay(sample);
    }

    /**
     * @brief 当前文案缓存。
     * @param widget 目标窗口。
     * @return 最近一次刷新算出的文案；用例用来断言「改设置后仍是最新采样」。
     */
    static BatteryDisplay display(const BatteryWidget& widget)
    {
        return widget.m_display;
    }
};
}  // namespace my_dock::widgets
