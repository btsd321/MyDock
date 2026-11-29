/**
 * @file   ModalScope.hpp
 * @brief  模态交互期间的 RAII 作用域：进入时占用自动隐藏，退出时交还并按需补排隐藏。
 *
 * @details
 * 打开菜单、模态对话框与设置窗口期间，dock 必须留在原位——一旦自动隐藏把 dock 滑走，
 * 菜单锚点就会错位、对话框也会被一起带走。每个这样的入口都是「占用 → 交互 → 交还」，
 * 手写时最怕中途出现 `return` 把「交还」那一半跳过去，dock 就再也不会自动隐藏了。
 *
 * 本类把这段生命周期绑到作用域上：构造即占用并取消已排定的隐藏，析构即交还并调用
 * 调用方给的收尾回调（通常是「光标不在 dock 上就补排一次隐藏」）。
 *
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
     * @brief 进入模态交互：占用自动隐藏并取消已排定的隐藏。
     * @param visibility 自动隐藏状态机。
     * @param onFinish 作用域结束时的收尾回调；可为空。
     */
    ModalScope(DockVisibilityController& visibility, FinishFn onFinish);

    /// @brief 交还自动隐藏并执行收尾回调。
    ~ModalScope();

    ModalScope(const ModalScope&) = delete;
    ModalScope& operator=(const ModalScope&) = delete;

private:
    DockVisibilityController& m_visibility;  ///< 自动隐藏状态机
    FinishFn m_onFinish;                     ///< 收尾回调
};
}  // namespace my_dock::ui
