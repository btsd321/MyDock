/**
 * @file   LaunchPadSlide.cpp
 * @brief  启动台逐列波浪动画的纯计算实现（判据见头文件）。
 */
#include <algorithm>

#include "launcher/LaunchPadSlide.hpp"

namespace my_dock::launcher
{
qreal easeOutCubic(qreal progress)
{
    const qreal clamped = std::clamp(progress, 0.0, 1.0);
    const qreal inverted = 1.0 - clamped;
    return 1.0 - inverted * inverted * inverted;
}

qint64 slideColumnDelayMs(qint32 position, qint32 columns)
{
    // 位置越界（调用方换过跨度、或条目被删到更少的列）先夹到合法范围，
    // 保证总时长与逐列可见度用同一份延迟
    const qint32 boundedColumns = qMax<qint32>(1, columns);
    const qint32 boundedPosition = std::clamp(position, 0, boundedColumns - 1);
    if (boundedPosition == 0)
    {
        // 第一列没有延迟；只有一列时也走这里，顺带避开下面 gaps 为 0 的除法
        return 0;
    }

    // 两条线取小：
    // - 固定步长：列数不多时每列固定延迟 kSlideColumnStaggerMs；
    // - 预算等比摊开：整段不超过 kMaxSlideStaggerMs，且最后一列恰好用满预算。
    // 预算那一路不能用「预算 / 列间隔数」的整数步长再乘位置：下取整会让最后一列差几毫秒
    // 到不了预算（200 列时 199×2 = 398 而不是 400），总时长与「最后一格就位」就不再同一口径
    const qint64 gaps = static_cast<qint64>(boundedColumns) - 1;
    const qint64 fixedDelay = static_cast<qint64>(boundedPosition) * kSlideColumnStaggerMs;
    const qint64 budgetDelay = kMaxSlideStaggerMs * static_cast<qint64>(boundedPosition) / gaps;
    return qMin(fixedDelay, budgetDelay);
}

qreal cellSlideVisibility(const SlideWaveState& state, qsizetype index, qint32 column)
{
    if (state.phase == SlidePhase::Idle)
    {
        return 1.0;
    }
    if (index < 0 || index >= state.cellCount)
    {
        return 1.0;
    }

    const qint32 columns = qMax<qint32>(1, state.columns);
    // 绝对列号先折算成波浪覆盖区间内的相对列（区间外的按端点处理），
    // 再按相位决定顺序：入场从左往右，退场反向（最右的已用列先走）。
    // 同一列的所有格子共用这个位置，因此整列同时起步、同时到位
    const qint32 relative = std::clamp(column - state.firstColumn, 0, columns - 1);
    const qint32 position =
        (state.phase == SlidePhase::Opening) ? relative : columns - 1 - relative;
    const qint64 local = state.elapsedMs - slideColumnDelayMs(position, columns);
    const qreal progress = std::clamp(static_cast<qreal>(local) / kSlideCellDurationMs, 0.0, 1.0);
    const qreal eased = easeOutCubic(progress);
    if (state.phase == SlidePhase::Opening)
    {
        return eased;
    }
    const qreal from = (index < state.startOpen.size()) ? state.startOpen.at(index) : 1.0;
    return from * (1.0 - eased);
}

qint64 slideTotalMs(qint32 columns)
{
    // 与逐列可见度共用 slideColumnDelayMs()：总时长恰好是「最后一格就位」的时刻，
    // 不会出现格子早已隐藏、窗口却还要空等几百毫秒才 close() 的情况
    const qint32 boundedColumns = qMax<qint32>(1, columns);
    return kSlideCellDurationMs + slideColumnDelayMs(boundedColumns - 1, boundedColumns);
}
}  // namespace my_dock::launcher
