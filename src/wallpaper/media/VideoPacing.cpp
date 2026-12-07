/**
 * @file   VideoPacing.cpp
 * @brief  VideoPacing 的实现：位置推进、单拍上限与落后对齐。
 */
#include <algorithm>

#include "wallpaper/media/VideoPacing.hpp"

namespace my_dock::wallpaper::media
{
/// @brief 回到位置 0（换来源时调用）。
void VideoPacing::reset()
{
    m_positionMs = 0;
}

/// @brief 当前解码位置（已解码帧的累计时长，毫秒）。
qint64 VideoPacing::positionMs() const
{
    return m_positionMs;
}

/**
 * @brief 本拍是否还需要再推进一帧。
 * @param targetMs 本拍应播到的墙钟位置。
 * @param advancedThisTick 本拍已经推进的帧数。
 * @return 位置还没超过目标、且没达到单拍上限时返回 true。
 * @note 判据是 `位置 <= 目标`：两者相等时仍要推进一帧，因为当前这一帧只覆盖到 `位置`。
 */
bool VideoPacing::shouldAdvance(qint64 targetMs, qint32 advancedThisTick) const
{
    if (advancedThisTick >= kMaxAdvanceFramesPerTick)
    {
        return false;
    }
    return m_positionMs <= targetMs;
}

/**
 * @brief 记录推进了一帧。
 * @param durationMs 该帧的显示时长（非正值按 1 计）。
 */
void VideoPacing::onAdvanced(qint64 durationMs)
{
    m_positionMs += std::max<qint64>(1, durationMs);
}

/**
 * @brief 落后是否已经超过容差。
 * @param targetMs 墙钟位置。
 * @return `位置 + kMaxVideoLagMs < 目标` 时返回 true。
 */
bool VideoPacing::shouldResync(qint64 targetMs) const
{
    return m_positionMs + kMaxVideoLagMs < targetMs;
}

/**
 * @brief 直接把位置对齐到墙钟位置（丢帧但不慢放）。
 * @param targetMs 墙钟位置。
 */
void VideoPacing::resyncTo(qint64 targetMs)
{
    m_positionMs = targetMs;
}
}  // namespace my_dock::wallpaper::media
