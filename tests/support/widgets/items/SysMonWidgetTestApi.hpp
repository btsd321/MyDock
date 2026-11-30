/**
 * @file   SysMonWidgetTestApi.hpp
 * @brief  `widgets::items::SysMonWidget` 的测试入口。
 *
 * @details
 * 系统监视小部件按 1 Hz 采样并重建行布局：用例要能读回缓存的行与图标、判断定时器是否在跑、
 * 强制走一次采样，才能在没有真实负载的机器上验证排版。这些入口收在这里，
 * `SysMonWidget.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "SysMonWidgetTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "widgets/items/SysMonWidget.hpp"

namespace my_dock::widgets
{
/**
 * @brief 系统监视小部件的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct SysMonWidgetTestApi
{
    /// @brief 取当前缓存的行（已启用行的副本）。
    static QList<SysMonLine> lines(const SysMonWidget& widget)
    {
        return widget.m_lines;
    }

    /// @brief 1 Hz 定时器是否在跑。
    static bool timerActive(const SysMonWidget& widget)
    {
        return widget.m_timerId != 0;
    }

    /// @brief 已缓存且非空的图标位图数量（验证图标缓存真的建起来了）。
    static qsizetype iconCount(const SysMonWidget& widget)
    {
        qsizetype count = 0;
        for (const QPixmap& icon : widget.m_icons)
        {
            if (!icon.isNull())
            {
                count += 1;
            }
        }
        return count;
    }

    /**
     * @brief 某一行的绘制几何是否已经按当前可见行重建过。
     * @param widget 目标窗口。
     * @param row 行标识。
     * @return 该行的文本矩形非空时返回 true。
     * @note 用来抓「行数没变但组合变了、布局没重建」这类回归。
     */
    static bool layoutReady(const SysMonWidget& widget, SysMonRow row)
    {
        return !widget.m_layouts[static_cast<qsizetype>(row)].textRect.isEmpty();
    }

    /// @brief 强制走一次采样 + 重建（等价于定时器到期）。
    static void refresh(SysMonWidget& widget)
    {
        widget.refreshSample();
    }
};
}  // namespace my_dock::widgets
