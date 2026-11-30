/**
 * @file   FolderMenuTestApi.hpp
 * @brief  `ui::FolderMenu` 的测试入口。
 *
 * @details
 * 文件夹子菜单靠真实光标位置与 350 ms 自动关闭轮询工作：无头用例既没有真光标，也等不起
 * 真实时间，还得断言「一次最多显示 N 项」的滚动窗口。这些入口收在这里，
 * `FolderMenu.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "FolderMenuTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "ui/common/FolderMenu.hpp"

namespace my_dock::ui
{
/**
 * @brief 文件夹子菜单的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct FolderMenuTestApi
{
    /**
     * @brief 注入光标位置并立即执行一次自动关闭判定。
     * @param menu 目标菜单。
     * @param globalPosition 屏幕坐标。
     */
    static void setPointer(FolderMenu& menu, const QPoint& globalPosition)
    {
        menu.m_pointerForTesting = globalPosition;
        menu.m_hasPointerForTesting = true;
        menu.pollPointer();
    }

    /**
     * @brief 设置自动关闭延迟。
     * @param menu 目标菜单。
     * @param delayMs 毫秒；0 表示下一次轮询立即关闭。
     */
    static void setAutoCloseDelay(FolderMenu& menu, qint32 delayMs)
    {
        menu.m_autoCloseDelayMs = delayMs < 0 ? 0 : delayMs;
    }

    /// @brief 当前第一个可见条目下标。
    static qsizetype firstVisible(const FolderMenu& menu)
    {
        return menu.m_firstVisible;
    }

    /// @brief 当前可见条目数。
    static qsizetype visibleCount(const FolderMenu& menu)
    {
        return menu.visibleCount();
    }

    /// @brief 当前生效的「一次最多显示」设置值（已夹到 1–20）。
    static qint32 maxVisibleItems(const FolderMenu& menu)
    {
        return menu.m_maxVisibleItems;
    }

    /**
     * @brief 指定绝对下标的条目矩形。
     * @param menu 目标菜单。
     * @param index 条目下标。
     * @return 条目矩形；不可见时为空。
     */
    static QRect entryRect(const FolderMenu& menu, qsizetype index)
    {
        return menu.entryRect(index);
    }
};
}  // namespace my_dock::ui
