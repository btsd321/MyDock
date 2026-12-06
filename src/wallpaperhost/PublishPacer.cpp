/**
 * @file   PublishPacer.cpp
 * @brief  PublishPacer 的实现：标称间隔、绝对截止时刻推进与落后对齐。
 */
#include "wallpaperhost/PublishPacer.hpp"

namespace my_dock::wallpaperhost
{
PublishPacer::PublishPacer(qint32 maxFps)
{
    setMaxFps(maxFps);
}

void PublishPacer::setMaxFps(qint32 maxFps)
{
    m_maxFps = qMax<qint32>(1, maxFps);
}

qint32 PublishPacer::maxFps() const
{
    return m_maxFps;
}

qint32 PublishPacer::intervalMs() const
{
    return qMax<qint32>(1, 1000 / m_maxFps);
}

void PublishPacer::align(qint64 nowMs)
{
    // 第一个截止时刻在「现在 + 一个间隔」：调用方随后按 intervalMs() 起表即可
    m_deadlineMs = nowMs + intervalMs();
}

qint64 PublishPacer::deadlineMs() const
{
    return m_deadlineMs;
}

qint32 PublishPacer::waitAfter(qint64 nowMs)
{
    const qint64 interval = intervalMs();
    const qint64 next = m_deadlineMs + interval;
    // 已经越过下一个截止时刻（单拍耗时 ≥ 间隔，或机器卡顿 / 休眠唤醒）：
    // 重新对齐到现在，不连发补拍
    if (nowMs >= next)
    {
        m_deadlineMs = nowMs + interval;
        return static_cast<qint32>(interval);
    }
    m_deadlineMs = next;
    return static_cast<qint32>(qMax<qint64>(1, next - nowMs));
}
}  // namespace my_dock::wallpaperhost
