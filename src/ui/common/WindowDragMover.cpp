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
    if (window == nullptr || event == nullptr || event->button() != Qt::LeftButton)
    {
        return false;
    }
    if (!allowed)
    {
        // 被拒绝的按下也要复位：否则上一次没收到 release 的拖动状态会留下来，
        // 之后在子控件上按住拖动时窗口会从无效偏移开始被拖走
        m_dragging = false;
        return false;
    }
    m_dragging = true;
    m_offset = event->globalPosition().toPoint() - window->frameGeometry().topLeft();
    event->accept();
    return true;
}

bool WindowDragMover::move(QWidget* window, QMouseEvent* event)
{
    if (window == nullptr || event == nullptr || !m_dragging)
    {
        return false;
    }
    if ((event->buttons() & Qt::LeftButton) == 0)
    {
        // 左键已经松开却没等到 release（被菜单 / 模态框抢走抓取、窗口被隐藏等）：
        // 在这里收尾，别让拖动标志一直悬着
        m_dragging = false;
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
