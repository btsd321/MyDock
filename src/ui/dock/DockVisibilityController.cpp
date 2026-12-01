/**
 * @file   DockVisibilityController.cpp
 * @brief  自动隐藏状态机的实现。
 */

#include "ui/dock/DockVisibilityController.hpp"

namespace my_dock::ui
{
DockVisibilityController::DockVisibilityController(QObject* parent) : QObject(parent)
{
    m_hideTimer.setSingleShot(true);
    m_hideTimer.setInterval(m_hideDelayMs);
    connect(&m_hideTimer, &QTimer::timeout, this, &DockVisibilityController::hideTimerFired);
}

void DockVisibilityController::setHideDelayMs(qint32 milliseconds)
{
    m_hideDelayMs = qMax<qint32>(0, milliseconds);
    m_hideTimer.setInterval(m_hideDelayMs);
}

qint32 DockVisibilityController::hideDelayMs() const
{
    return m_hideDelayMs;
}

void DockVisibilityController::setAutoHide(bool enabled)
{
    m_autoHide = enabled;
    if (!enabled)
    {
        // 关掉自动隐藏就不该再有待执行的收起
        cancelHide();
    }
}

void DockVisibilityController::setLaunchPadActive(bool active)
{
    m_launchPadActive = active;
}

void DockVisibilityController::setGeometryReady(bool ready)
{
    m_geometryReady = ready;
}

void DockVisibilityController::setExternalDragActive(bool active)
{
    m_externalDragActive = active;
    if (active)
    {
        // 已经排上的隐藏必须立刻撤掉：拖拽进入时 dock 滑走，用户就没有可释放的目标
        cancelHide();
    }
}

bool DockVisibilityController::isHidden() const
{
    return m_hidden;
}

bool DockVisibilityController::isDoNotDisturb() const
{
    return m_doNotDisturb;
}

bool DockVisibilityController::isUserHidden() const
{
    return m_userHidden;
}

bool DockVisibilityController::isContextMenuOpen() const
{
    return m_contextMenuOpen;
}

bool DockVisibilityController::isExternalDragActive() const
{
    return m_externalDragActive;
}

void DockVisibilityController::setContextMenuOpen(bool open)
{
    m_contextMenuOpen = open;
    if (open)
    {
        cancelHide();
    }
}

void DockVisibilityController::setFolderMenuOpen(bool open)
{
    m_folderMenuOpen = open;
    if (open)
    {
        // 列表菜单展开时 dock 必须留在屏幕上：指针要能在别的图标上点选
        cancelHide();
    }
}

void DockVisibilityController::setPressActive(bool active)
{
    // 只保留「按下开始就撤掉已排的隐藏」这一条语义；按下状态本身不再参与谓词判断，
    // 因此不存成员（见 shouldScheduleHide() 的说明）。
    if (active)
    {
        cancelHide();
    }
}

void DockVisibilityController::setUserHidden(bool hidden)
{
    m_userHidden = hidden;
}

bool DockVisibilityController::shouldScheduleHide() const
{
    // 启动台正在建索引或已经铺满屏幕：此时隐藏 dock，关闭启动台后 dock 会停在屏幕外，
    // 用户得再摸一次屏幕边缘才能唤出
    if (m_launchPadActive)
    {
        return false;
    }
    // 免打扰 / 用户主动隐藏的语义就是「保持藏起来」：再排一次延迟隐藏没有意义，
    // 而且会让「隐藏后贴边唤出」的判断与状态机自身不一致
    if (m_doNotDisturb || m_userHidden)
    {
        return false;
    }
    // 关掉自动隐藏、已经隐藏、菜单打开、外部拖拽压着或尺寸尚未初始化时都不排队。
    // 条目按下不在这里判：按下开始时会 cancelHide()（见 setPressActive），
    // 而所有 scheduleHide() 的调用点都在 endPress() 之后，再放一条只会是死条件
    return m_autoHide && !m_hidden && !m_contextMenuOpen && !m_folderMenuOpen &&
           !m_externalDragActive && m_geometryReady;
}

bool DockVisibilityController::scheduleHide()
{
    if (!shouldScheduleHide())
    {
        return false;
    }
    m_hideTimer.start();
    return true;
}

void DockVisibilityController::cancelHide()
{
    m_hideTimer.stop();
}

bool DockVisibilityController::isHidePending() const
{
    return m_hideTimer.isActive();
}

void DockVisibilityController::enterDoNotDisturb()
{
    cancelHide();
    m_doNotDisturb = true;
    m_userHidden = true;
}

void DockVisibilityController::leaveDoNotDisturb()
{
    m_doNotDisturb = false;
}

void DockVisibilityController::markHidden()
{
    m_hidden = true;
    cancelHide();
}

void DockVisibilityController::markShown()
{
    m_hidden = false;
    // 只要 dock 重新可见就结束免打扰：否则「可见 + 免打扰」会让贴边唤出永久失效，
    // 菜单还会继续显示「显示Dock」
    m_doNotDisturb = false;
    m_userHidden = false;
    cancelHide();
}
}  // namespace my_dock::ui
