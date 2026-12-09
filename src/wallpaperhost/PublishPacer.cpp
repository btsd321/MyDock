/**
 * @file   PublishPacer.cpp
 * @brief  PublishPacer 的实现：精确间隔、绝对截止时刻推进与落后对齐。
 */
#include <QtMath>

#include "wallpaper/common/geometry/BackdropFrameRate.hpp"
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

void PublishPacer::setDisplayRefreshHz(qreal refreshHz)
{
    m_refreshHz = refreshHz > 1.0 ? refreshHz : 0.0;
}

qint32 PublishPacer::maxFps() const
{
    return m_maxFps;
}

qreal PublishPacer::displayRefreshHz() const
{
    return m_refreshHz;
}

qint64 PublishPacer::intervalUs() const
{
    // 刷新率已知且成整数比：每帧占「整数个刷新周期」，上屏时长才恒定。
    // 周期数用 dock 侧同一份判定（wallpaper::refreshPeriodsFor），两端不会各自调参漂移
    const qint32 periods = wallpaper::refreshPeriodsFor(m_maxFps, m_refreshHz);
    if (periods > 0)
    {
        return qMax<qint64>(1, qRound64(1000000.0 * periods / m_refreshHz));
    }
    return qMax<qint64>(1, qRound64(1000000.0 / static_cast<qreal>(m_maxFps)));
}

void PublishPacer::align(qint64 nowUs)
{
    // 第一个截止时刻在「现在 + 一个间隔」：调用方随后按 intervalUs() 起表即可
    m_deadlineUs = nowUs + intervalUs();
}

qint64 PublishPacer::deadlineUs() const
{
    return m_deadlineUs;
}

qint64 PublishPacer::waitAfter(qint64 nowUs)
{
    const qint64 interval = intervalUs();
    const qint64 next = m_deadlineUs + interval;
    // 已经越过下一个截止时刻（单拍耗时 ≥ 间隔，或机器卡顿 / 休眠唤醒）：
    // 重新对齐到现在，不连发补拍
    if (nowUs >= next)
    {
        m_deadlineUs = nowUs + interval;
        return interval;
    }
    m_deadlineUs = next;
    return qMax<qint64>(1, next - nowUs);
}
}  // namespace my_dock::wallpaperhost
