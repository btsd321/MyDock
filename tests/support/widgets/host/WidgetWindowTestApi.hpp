/**
 * @file   WidgetWindowTestApi.hpp
 * @brief  `widgets::WidgetWindow` 的测试入口。
 *
 * @details
 * 窗口基类的右键菜单要能「构建但不 exec」，删除请求也要能「只标记、不真的交给宿主」，
 * 否则无头用例既开不了菜单也扛不住窗口销毁。这些入口收在这里，`WidgetWindow.hpp`
 * 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "WidgetWindowTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "widgets/host/WidgetWindow.hpp"

namespace my_dock::widgets
{
/**
 * @brief 窗口基类的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct WidgetWindowTestApi
{
    /**
     * @brief 构建右键菜单，供用例检查菜单项而不 exec()。
     * @param window 目标窗口。
     * @return 新建的菜单（无父对象），调用方负责 delete。
     */
    static QMenu* createContextMenu(WidgetWindow& window)
    {
        return window.createContextMenu();
    }

    /// @brief 菜单里是否已经选了「删除」但还没真正请求宿主。
    static bool removePending(const WidgetWindow& window)
    {
        return window.m_removeRequested;
    }

    /// @brief 执行 exec() 返回后那段「把删除请求交给宿主」的逻辑。
    static void completePendingRemove(WidgetWindow& window)
    {
        window.consumeRemoveRequest();
    }
};
}  // namespace my_dock::widgets
