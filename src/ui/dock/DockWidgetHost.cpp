/**
 * @file   DockWidgetHost.cpp
 * @brief  小部件宿主缓存的实现。
 */

#include <algorithm>
#include <utility>

#include "ui/dock/DockWidgetHost.hpp"

namespace my_dock::ui
{
DockWidgetHost::DockWidgetHost(QObject* parent) : QObject(parent)
{
    // 不传 parent：所有权只归 m_supervisor，避免子对象树与智能指针重复删除
    m_supervisor.reset(new widgets::WidgetHostSupervisor());
}

widgets::WidgetHostSupervisor& DockWidgetHost::supervisor()
{
    return *m_supervisor;
}

bool DockWidgetHost::isStarted() const
{
    return m_started;
}

void DockWidgetHost::markStarted()
{
    m_started = true;
}

bool DockWidgetHost::autoStart() const
{
    return m_autoStart;
}

void DockWidgetHost::setAutoStart(bool enabled)
{
    m_autoStart = enabled;
}

DockWidgetHost::HostState DockWidgetHost::state() const
{
    return m_state;
}

void DockWidgetHost::setState(HostState state)
{
    m_state = state;
}

bool DockWidgetHost::isReady() const
{
    return m_state == HostState::Ready;
}

const QList<widgets::WidgetInstance>& DockWidgetHost::instances() const
{
    return m_instances;
}

void DockWidgetHost::setInstances(QList<widgets::WidgetInstance> instances)
{
    m_instances = std::move(instances);
}

bool DockWidgetHost::allVisible() const
{
    if (m_instances.isEmpty())
    {
        return false;
    }
    return std::all_of(m_instances.cbegin(), m_instances.cend(),
                       [](const widgets::WidgetInstance& instance)
                       {
                           return instance.visible;
                       });
}

const widgets::WidgetInstance* DockWidgetHost::findVisibleCandidate(widgets::WidgetType type) const
{
    for (const widgets::WidgetInstance& instance : m_instances)
    {
        if (instance.type == type && !instance.quarantined)
        {
            return &instance;
        }
    }
    return nullptr;
}

const QHash<QString, QString>& DockWidgetHost::quarantineReasons() const
{
    return m_quarantineReasons;
}

void DockWidgetHost::recordQuarantined(const QString& instanceId, const QString& reason)
{
    m_quarantineReasons.insert(instanceId, reason);
}

bool DockWidgetHost::beginAdd(widgets::WidgetType type)
{
    if (m_pendingAdds.contains(type))
    {
        return false;
    }
    m_pendingAdds.append(type);
    return true;
}

bool DockWidgetHost::isAddPending(widgets::WidgetType type) const
{
    return m_pendingAdds.contains(type);
}

void DockWidgetHost::finishAdd(widgets::WidgetType type)
{
    m_pendingAdds.removeAll(type);
}

void DockWidgetHost::clearPendingAdds()
{
    m_pendingAdds.clear();
}

void DockWidgetHost::clearAll()
{
    m_instances.clear();
    m_quarantineReasons.clear();
    m_pendingAdds.clear();
}
}  // namespace my_dock::ui
