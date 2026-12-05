/**
 * @file   DockWorkAreaController.cpp
 * @brief  工作区预留实现：AppBar 的注册、预留与释放。
 */
#include <QLoggingCategory>

#include "ui/dock/DockWorkAreaController.hpp"

namespace my_dock::ui
{
namespace
{
Q_LOGGING_CATEGORY(lcDockWorkArea, "mydock.dock.workarea")
}  // namespace

DockWorkAreaController::DockWorkAreaController(QObject* parent) : QObject(parent)
{
}

bool DockWorkAreaController::apply(quintptr hwnd, const QRect& dockRect, Qt::Edge edge)
{
    if (hwnd == 0)
    {
        // 窗口还没显示：此时 winId() 会强制创建原生窗口并绑到错误的屏幕，留给 showEvent 处理
        return false;
    }
    if (!m_appBar.isAttached() && !m_appBar.attach(reinterpret_cast<HWND>(hwnd)))
    {
        qCWarning(lcDockWorkArea) << "AppBar attach failed";
        return false;
    }
    QRect applied;
    if (!m_appBar.reserve(dockRect, edge, &applied))
    {
        qCWarning(lcDockWorkArea) << "AppBar reserve failed";
        return false;
    }
    qCInfo(lcDockWorkArea) << "AppBar reserved" << applied;
    return true;
}

void DockWorkAreaController::release()
{
    if (!m_appBar.isAttached())
    {
        return;
    }
    m_appBar.detach();
    emit released();
}

bool DockWorkAreaController::isAttached() const
{
    return m_appBar.isAttached();
}

quint32 DockWorkAreaController::callbackMessage() const
{
    return m_appBar.callbackMessage();
}
}  // namespace my_dock::ui
