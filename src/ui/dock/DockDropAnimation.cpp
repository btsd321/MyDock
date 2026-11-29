/**
 * @file   DockDropAnimation.cpp
 * @brief  让位动画的步进实现（数值含义见头文件）。
 */
#include <QtMath>

#include "ui/dock/DockDropAnimation.hpp"

namespace my_dock::ui
{

void DockDropAnimation::setOpenTarget(bool open)
{
    m_openTarget = open;
}

bool DockDropAnimation::openTarget() const
{
    return m_openTarget;
}

void DockDropAnimation::refreshTargets(qsizetype count, qreal stride, qsizetype insertIndex)
{
    m_targets.resize(count);
    if (m_offsets.size() != count)
    {
        m_offsets.resize(count);
    }
    for (qsizetype i = 0; i < count; ++i)
    {
        // 插入位可见时，插入点及其之后的条目让开一格；其余（含容器落点、插入点之前）不动
        const bool shift = m_openTarget && insertIndex >= 0 && i >= insertIndex;
        m_targets[i] = shift ? stride : 0.0;
    }
}

void DockDropAnimation::setTargets(const QList<qreal>& targets)
{
    m_targets = targets;
}

qreal DockDropAnimation::open() const
{
    return m_open;
}

const QList<qreal>& DockDropAnimation::offsets() const
{
    return m_offsets;
}

QList<qreal>& DockDropAnimation::offsets()
{
    return m_offsets;
}

const QList<qreal>& DockDropAnimation::targets() const
{
    return m_targets;
}

QList<qreal>& DockDropAnimation::targets()
{
    return m_targets;
}

void DockDropAnimation::beginShift(qsizetype count)
{
    // 只清目标：上一次拖拽或落位的残余偏移交给定时器继续收敛，起拖瞬间不会跳一下
    m_targets.fill(0.0, count);
    if (m_offsets.size() != count)
    {
        m_offsets.fill(0.0, count);
    }
}

void DockDropAnimation::clear()
{
    m_open = 0.0;
    m_openTarget = false;
    m_offsets.clear();
    m_targets.clear();
    stop();
}

bool DockDropAnimation::advance(qsizetype count)
{
    const qreal frameMs = static_cast<qreal>(m_timer.interval());
    const qreal alpha = 1.0 - qExp(-frameMs / kTauMs);
    const qreal openGoal = m_openTarget ? 1.0 : 0.0;
    m_open += (openGoal - m_open) * alpha;
    if (qAbs(openGoal - m_open) <= kOpenEpsilon)
    {
        m_open = openGoal;
    }
    bool moving = qAbs(openGoal - m_open) > kOpenEpsilon;

    if (m_offsets.size() != count)
    {
        m_offsets.resize(count);
    }
    for (qsizetype i = 0; i < count; ++i)
    {
        const qreal target = (i < m_targets.size()) ? m_targets.at(i) : 0.0;
        qreal& offset = m_offsets[i];
        offset += (target - offset) * alpha;
        if (qAbs(target - offset) <= kOffsetEpsilon)
        {
            offset = target;
        }
        else
        {
            moving = true;
        }
    }
    return moving;
}

void DockDropAnimation::start()
{
    m_timer.start();
}

void DockDropAnimation::stop()
{
    m_timer.stop();
}

bool DockDropAnimation::running() const
{
    return m_timer.isActive();
}

QTimer& DockDropAnimation::timer()
{
    return m_timer;
}

const QTimer& DockDropAnimation::timer() const
{
    return m_timer;
}
}  // namespace my_dock::ui
