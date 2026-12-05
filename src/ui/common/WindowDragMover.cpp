/**
 * @file   WindowDragMover.cpp
 * @brief  WindowDragMover 的实现：三个鼠标事件到窗口位置的最小换算。
 */
#include <QMouseEvent>
#include <QWidget>

#include "ui/common/WindowDragMover.hpp"

namespace my_dock::ui
{
bool WindowDragMover::press(QWidget* window, QMouseEvent* event, bool allowed)
{
    if (window == nullptr || event == nullptr || !allowed || event->button() != Qt::LeftButton)
    {
        return false;
    }
    m_dragging = true;
    m_offset = event->globalPosition().toPoint() - window->frameGeometry().topLeft();
    event->accept();
    return true;
}

bool WindowDragMover::move(QWidget* window, QMouseEvent* event)
{
    if (window == nullptr || event == nullptr || !m_dragging ||
        (event->buttons() & Qt::LeftButton) == 0)
    {
        return false;
    }
    window->move(event->globalPosition().toPoint() - m_offset);
    event->accept();
    return true;
}

void WindowDragMover::release(QMouseEvent* event)
{
    // 只响应左键释放：拖动中再按一下右键，它的 release 不该结束拖动
    if (event != nullptr && event->button() == Qt::LeftButton)
    {
        m_dragging = false;
    }
}

bool WindowDragMover::isDragging() const
{
    return m_dragging;
}
}  // namespace my_dock::ui
