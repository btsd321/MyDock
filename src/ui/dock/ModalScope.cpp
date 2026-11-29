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
    // 占用期间不排隐藏：菜单 / 对话框是独立窗口，dock 一滑走锚点就错位
    m_visibility.setContextMenuOpen(true);
}

ModalScope::~ModalScope()
{
    m_visibility.setContextMenuOpen(false);
    if (m_onFinish)
    {
        m_onFinish();
    }
}
}  // namespace my_dock::ui
