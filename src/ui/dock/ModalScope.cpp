/**
 * @file   ModalScope.cpp
 * @brief  模态交互占用作用域的实现（契约见头文件）。
 */
#include <utility>

#include "ui/dock/DockVisibilityController.hpp"
#include "ui/dock/ModalScope.hpp"

namespace my_dock::ui
{
ModalScope::ModalScope(DockVisibilityController& visibility, FinishFn onFinish)
    : m_visibility(visibility), m_onFinish(std::move(onFinish))
{
    // 最外层的判断必须在占用之前：嵌套时里层看到的是 true，交还不归它管
    m_outermost = !m_visibility.isContextMenuOpen();
    // 显式取消已排定的隐藏：不能依赖 setContextMenuOpen() 内部的副作用——
    // 菜单 / 对话框是独立窗口，dock 一滑走锚点就错位
    m_visibility.cancelHide();
    m_visibility.setContextMenuOpen(true);
}

ModalScope::~ModalScope()
{
    // 里层作用域不交还：外层还在用它（否则菜单还在屏幕上时就能排隐藏了）
    if (!m_outermost)
    {
        return;
    }
    m_visibility.setContextMenuOpen(false);
    if (m_onFinish)
    {
        m_onFinish();
    }
}
}  // namespace my_dock::ui
