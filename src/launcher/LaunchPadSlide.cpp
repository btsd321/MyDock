/**
 * @file   LaunchPadSlide.cpp
 * @brief  启动台波浪动画的纯计算实现（判据见头文件）。
 */
#include <algorithm>

#include "launcher/LaunchPadSlide.hpp"

namespace my_dock::launcher
{
namespace
{
/**
 * @brief 第 slot 个格子的起始延迟。
 * @param slot 动画顺序里的位置（入场是下标，退场是倒序下标）。
 * @return 延迟毫秒；超过上限时按上限。
 */
qint64 staggerDelay(qsizetype slot)
{
    return std::min<qint64>(static_cast<qint64>(slot) * kSlideCellStaggerMs, kMaxSlideStaggerMs);
}
}  // namespace

qreal easeOutCubic(qreal progress)
{
    const qreal clamped = std::clamp(progress, 0.0, 1.0);
    const qreal inverted = 1.0 - clamped;
    return 1.0 - inverted * inverted * inverted;
}

qreal cellSlideVisibility(const SlideWaveState& state, qsizetype index)
{
    if (state.phase == SlidePhase::Idle)
    {
        return 1.0;
    }
    if (index < 0 || index >= state.cellCount)
    {
        return 1.0;
    }

    // 入场按编号从 0 开始；退场反向，最后一格先走，倒着收回去
    const qint64 delay = (state.phase == SlidePhase::Opening)
                             ? staggerDelay(index)
                             : staggerDelay(state.cellCount - 1 - index);
    const qint64 local = state.elapsedMs - delay;
    const qreal progress = std::clamp(static_cast<qreal>(local) / kSlideCellDurationMs, 0.0, 1.0);
    const qreal eased = easeOutCubic(progress);
    if (state.phase == SlidePhase::Opening)
    {
        return eased;
    }
    const qreal from = (index < state.startOpen.size()) ? state.startOpen.at(index) : 1.0;
    return from * (1.0 - eased);
}

qint64 slideTotalMs(qsizetype cellCount)
{
    // 总时长按「单格时长 + 最后一格的**未封顶**延迟」算：每格延迟封顶只影响开始时间，
    // 最后一格结束得多晚就得多晚收尾，否则退场会在格子还看得见时就 close()
    const qint64 lastDelay = std::max<qsizetype>(0, cellCount - 1) * kSlideCellStaggerMs;
    return kSlideCellDurationMs + lastDelay;
}
}  // namespace my_dock::launcher
