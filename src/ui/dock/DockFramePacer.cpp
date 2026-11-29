/**
 * @file   DockFramePacer.cpp
 * @brief  帧节奏控制器实现（节拍合并与慢帧降档，说明见头文件）。
 */
#include <QLoggingCategory>
#include <algorithm>
#include <array>
#include <utility>

#include "core/DockSettings.hpp"
#include "ui/dock/DockFramePacer.hpp"

Q_LOGGING_CATEGORY(lcDockFramePace, "mydock.dock.framepace")

namespace my_dock::ui
{
namespace
{
/// 连续多少帧超预算才降一档：太灵敏会被计时抖动触发，太钝则卡顿明显后才降。
constexpr qint32 kSlowFramesBeforeDowngrade = 20;

/// 与节拍点的容差（毫秒）：差值在这个范围内直接画，不必再等一次定时器。
constexpr qint32 kFramePaceToleranceMs = 2;
}  // namespace

void DockFramePacer::configure(RepaintFn repaint, IntervalFn onIntervalChanged)
{
    m_repaint = std::move(repaint);
    m_onIntervalChanged = std::move(onIntervalChanged);

    m_pacer.setSingleShot(true);
    QObject::connect(&m_pacer, &QTimer::timeout, &m_pacer,
                     [this]()
                     {
                         repaintNow();
                     });
}

void DockFramePacer::applyUserFrameRate(qint32 fps)
{
    // 档位表与吸附规则只在 core 里维护一份：手改配置的越界值也收敛到四档
    m_effectiveFps = core::snapRenderFps(fps);
    m_slowPaintFrames = 0;
    publishInterval();
}

void DockFramePacer::notePaintCost(qint32 costMs, bool painted)
{
    if (!painted || m_effectiveFps <= core::kMinRenderFps)
    {
        m_slowPaintFrames = 0;
        return;
    }
    // 超过预算 80% 记为慢帧（留 20% 余量，避免把计时抖动当成压力）；
    // 中间夹一帧快帧就清零，只有持续超预算才会降档
    const qint32 budget = qMax<qint32>(1, 1000 / m_effectiveFps);
    if (costMs * 5 <= budget * 4)
    {
        m_slowPaintFrames = 0;
        return;
    }
    if (++m_slowPaintFrames < kSlowFramesBeforeDowngrade)
    {
        return;
    }
    m_slowPaintFrames = 0;
    // 档位表只在 core 维护：降一档 = 取当前档位的下一档（120→90→60→30）。
    // 已在最低档时上面已提前返回，这里必然能取到更小的一档
    const std::array<qint32, 4>& levels = core::renderFpsLevels();
    const auto current = std::lower_bound(levels.begin(), levels.end(), m_effectiveFps);
    m_effectiveFps = current == levels.begin() ? levels.front() : *(current - 1);
    publishInterval();
    qCInfo(lcDockFramePace) << "render fps downgraded to" << m_effectiveFps;
}

void DockFramePacer::requestRepaint()
{
    // 已经排定一帧：这次请求把它带走，不重复安排，靠合并把绘制压到帧率上限
    if (m_pacer.isActive())
    {
        return;
    }
    // 还没画过任何一帧时按「已到期」处理，立即画出第一帧
    const qint64 elapsed = m_lastPaintClock.isValid() ? m_lastPaintClock.elapsed() : m_intervalMs;
    const qint64 remaining = static_cast<qint64>(m_intervalMs) - elapsed;
    // 已经到期（或只差调度抖动）：立即重绘，并把节拍起点对齐到这一帧
    if (remaining <= kFramePaceToleranceMs)
    {
        repaintNow();
        return;
    }
    m_pacer.start(static_cast<qint32>(remaining));
}

void DockFramePacer::markPainted()
{
    m_lastPaintClock.restart();
}

qint32 DockFramePacer::effectiveFps() const
{
    return m_effectiveFps;
}

void DockFramePacer::publishInterval()
{
    m_intervalMs = 1000 / m_effectiveFps;
    if (m_onIntervalChanged)
    {
        m_onIntervalChanged(m_effectiveFps, m_intervalMs);
    }
}

void DockFramePacer::repaintNow()
{
    m_lastPaintClock.restart();
    if (m_repaint)
    {
        m_repaint();
    }
}
}  // namespace my_dock::ui
