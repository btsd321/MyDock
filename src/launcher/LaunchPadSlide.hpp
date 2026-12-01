/**
 * @file   LaunchPadSlide.hpp
 * @brief  启动台入场 / 退场波浪的纯计算：逐格可见度与整段时长。
 *
 * @details
 * 启动台打开时图标从 dock 所在边「波浪式」滑入：按格子序号逐格延迟、每格用 ease-out
 * 曲线走到完全可见；关闭时反向，最后一格先走。这里只算两件事：
 * - `cellSlideVisibility()`：某个格子此刻的可见度 0..1；
 * - `slideTotalMs()`：整段动画的总时长（用于判断「播完了」）。
 *
 * 窗口负责计时器、相位与几何位移，本文件不依赖 QWidget，可无 GUI 单测。
 */
#pragma once

#include <QList>
#include <QtGlobal>

namespace my_dock::launcher
{
/**
 * @brief 入场 / 退场波浪的相位。
 */
enum class SlidePhase
{
    Idle,     ///< 没有动画：所有格子完全可见
    Opening,  ///< 入场：按序号从前往后
    Closing,  ///< 退场：按序号从后往前
};

/// @brief 单格动画时长（毫秒）。
inline constexpr qint64 kSlideCellDurationMs = 350;

/// @brief 相邻格子之间的延迟（毫秒）。
inline constexpr qint64 kSlideCellStaggerMs = 25;

/// @brief 单格延迟的上限（毫秒）：第 17 格之后的格子与第 16 格同时开始。
inline constexpr qint64 kMaxSlideStaggerMs = 400;

/**
 * @brief 一段波浪动画的输入快照。
 */
struct SlideWaveState
{
    SlidePhase phase{SlidePhase::Idle};  ///< 当前相位
    qint64 elapsedMs{0};                 ///< 已经过的时间
    qsizetype cellCount{0};              ///< 参与动画的格子数
    QList<qreal> startOpen;              ///< 退场起点（入场不用）；下标与格子对齐
};

/**
 * @brief ease-out cubic 缓动。
 * @param progress 0..1 的线性进度。
 * @return 缓动后的进度；越界值先夹到 0..1。
 */
qreal easeOutCubic(qreal progress);

/**
 * @brief 某格此刻的可见度。
 * @param state 动画快照。
 * @param index 格子下标。
 * @return 0（完全隐藏）..1（完全可见）；相位为 Idle 或下标越界时返回 1。
 */
qreal cellSlideVisibility(const SlideWaveState& state, qsizetype index);

/**
 * @brief 整段波浪动画的总时长。
 * @param cellCount 参与动画的格子数。
 * @return 单格时长 + 最后一格的延迟（延迟按 `kMaxSlideStaggerMs` 封顶，与逐格可见度同一口径）。
 */
qint64 slideTotalMs(qsizetype cellCount);
}  // namespace my_dock::launcher
