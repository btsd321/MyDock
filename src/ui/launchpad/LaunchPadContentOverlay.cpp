/**
 * @file   LaunchPadContentOverlay.cpp
 * @brief  LaunchPadContentOverlay 的实现：把绘制转给启动台窗口。
 */
#include <QPainter>
#include <QPaintEvent>

#include "ui/launchpad/LaunchPadContentOverlay.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"

namespace my_dock::ui
{
LaunchPadContentOverlay::LaunchPadContentOverlay(LaunchPadWindow* window)
    : QWidget(window), m_window(window)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
}

void LaunchPadContentOverlay::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    if (m_window == nullptr)
    {
        return;
    }
    QPainter painter(this);
    m_window->paintContent(painter);
}
}  // namespace my_dock::ui
