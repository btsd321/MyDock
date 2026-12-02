/**
 * @file   DockDropAnimation.cpp
 * @brief  让位动画的步进实现（数值含义见头文件）。
 */
#include <QtMath>

#include "ui/dock/DockDropAnimation.hpp"

namespace my_dock::ui
{
namespace
{
/// 默认帧间隔（毫秒）：60 帧/秒。窗口会按实际帧率覆盖它，这里只保证未设置时可用。
constexpr qint32 kDefaultIntervalMs = 16;
}  // namespace

DockDropAnimation::DockDropAnimation()
{
    m_timer.setSingleShot(false);
    // 精确定时器：16ms 的 CoarseTimer 会被 Windows 的 15.625ms 精度量化成 31ms（=31fps），
    // 拖入让位动画会明显一顿一顿
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(kDefaultIntervalMs);
}

void DockDropAnimation::setOpenTarget(bool open)
{
    m_openTarget = open;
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

QList<qreal>& DockDropAnimation::targets()
{
    return m_targets;
}

void DockDropAnimation::beginShift(qsizetype count)
{
    // 起拖时必须收起占位块：目标留着 true 的话，下一次落点会以「已经展开」的姿态跳出来
    m_openTarget = false;
    m_targets.fill(0.0, count);
    // 保留在途偏移，接着收敛；只在条目数变了时补 / 截尾部
    m_offsets.resize(count);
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
    // 间隔为 0 会让 alpha 恒为 0（永不收敛）而定时器持续触发，等于忙等
    if (m_timer.interval() <= 0)
    {
        m_timer.setInterval(kDefaultIntervalMs);
    }
    m_timer.start();
}

void DockDropAnimation::stop()
{
    m_timer.stop();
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
