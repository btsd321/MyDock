/**
 * @file   VideoPacing.cpp
 * @brief  VideoPacing 的实现：位置推进、单拍上限与落后对齐。
 */
#include <algorithm>

#include "wallpaper/media/VideoPacing.hpp"

namespace my_dock::wallpaper::media
{
void VideoPacing::reset()
{
    m_positionMs = 0;
}

qint64 VideoPacing::positionMs() const
{
    return m_positionMs;
}

bool VideoPacing::shouldAdvance(qint64 targetMs, qint32 advancedThisTick) const
{
    if (advancedThisTick >= kMaxAdvanceFramesPerTick)
    {
        return false;
    }
    return m_positionMs <= targetMs;
}

void VideoPacing::onAdvanced(qint64 durationMs)
{
    m_positionMs += std::max<qint64>(1, durationMs);
}

bool VideoPacing::shouldResync(qint64 targetMs) const
{
    return m_positionMs + kMaxVideoLagMs < targetMs;
}

void VideoPacing::resyncTo(qint64 targetMs)
{
    m_positionMs = targetMs;
}
}  // namespace my_dock::wallpaper::media
