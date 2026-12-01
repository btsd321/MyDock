/**
 * @file   ModalScope.hpp
 * @brief  模态交互期间的 RAII 作用域：进入时占用自动隐藏，退出时交还并按需补排隐藏。
 *
 * @details
 * 打开菜单、模态对话框与设置窗口期间，dock 必须留在原位——一旦自动隐藏把 dock 滑走，
 * 菜单锚点就会错位、对话框也会被一起带走。每个这样的入口都是「占用 → 交互 → 交还」，
 * 手写时最怕中途出现 `return` 把「交还」那一半跳过去，dock 就再也不会自动隐藏了。
 *
 * 本类把这段生命周期绑到作用域上：构造即取消已排定的隐藏并占用自动隐藏，析构即交还并
 * 调用调用方给的收尾回调。
 *
 * @note 可以嵌套：`contextMenuEvent()` 持有作用域期间，设置 / 电源热键会在菜单的事件循环
 *       里再开一个模态窗口。占用状态按嵌套深度计数，只有最外层析构时才真正交还并执行
 *       各自的收尾回调。
 * @note **收尾工作必须写在 `onFinish` 里**：作用域存活期间 `shouldScheduleHide()` 一律为
 *       false，写在作用域之后的 `scheduleHide()` 会被静默丢弃。回调执行时占用已经交还。
 * @note 只依赖 `DockVisibilityController`，不涉及具体菜单 / 对话框类型。
 */
#pragma once

#include <functional>

namespace my_dock::ui
{
class DockVisibilityController;

/**
 * @brief 模态交互的占用作用域。
 */
class ModalScope
{
public:
    /// @brief 作用域结束时要执行的收尾（补排隐藏、恢复焦点等）。
    using FinishFn = std::function<void()>;

    /**
     * @brief 进入模态交互：取消已排定的隐藏并占用自动隐藏。
     * @param visibility 自动隐藏状态机。
     * @param onFinish 作用域结束时的收尾回调；可为空。
     * @note 回调在**交还占用之后**、最外层作用域析构时执行一次。
     */
    ModalScope(DockVisibilityController& visibility, FinishFn onFinish);

    /// @brief 交还自动隐藏；最外层退出时执行收尾回调。
    ~ModalScope();

    ModalScope(const ModalScope&) = delete;
    ModalScope& operator=(const ModalScope&) = delete;

private:
    DockVisibilityController& m_visibility;  ///< 自动隐藏状态机
    FinishFn m_onFinish;                     ///< 收尾回调
    bool m_outermost{false};                 ///< 是否最外层作用域（只有它负责交还）
};
}  // namespace my_dock::ui
