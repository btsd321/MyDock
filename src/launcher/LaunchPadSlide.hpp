/**
 * @file   LaunchPadSlide.hpp
 * @brief  启动台入场 / 退场波浪的纯计算：逐列可见度与整段时长。
 *
 * @details
 * 启动台打开时图标从 dock 所在边「波浪式」滑入：**按列**逐列延迟（同一列的格子同时起步）、
 * 每列用 ease-out 曲线走到完全可见；关闭时反向，最右一列先走。
 * 波浪以「列」为单位而不是以条目下标为单位：一屏可能有几十列、上百个条目，按条目逐个起步
 * 会把整段动画拖到数秒（100 个条目约 2.5 秒），而按列推进在几十列的量级下始终是一段短促的
 * 横扫。波浪还只覆盖**实际用到的列区间**（`firstColumn` + `columns`）：最后一排不满、或过滤后
 * 只剩几列结果时，不从第 0 列 / 网格最后一列起算，否则开头或结尾会有一段「屏幕不动但输入
 * 被屏蔽」的空等。这里只算三件事：
 * - `slideColumnDelayMs()`：某一列（波浪位置）的起始延迟；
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
    Opening,  ///< 入场：按列号从左往右
    Closing,  ///< 退场：按列号从右往左
};

/// @brief 单列动画时长（毫秒）。
inline constexpr qint64 kSlideCellDurationMs = 350;

/// @brief 相邻两列之间的延迟（毫秒）。
inline constexpr qint64 kSlideColumnStaggerMs = 25;

/// @brief 整段波浪的延迟预算上限（毫秒）：列数多时逐列延迟按它等比缩小。
inline constexpr qint64 kMaxSlideStaggerMs = 400;

/**
 * @brief 一段波浪动画的输入快照。
 */
struct SlideWaveState
{
    SlidePhase phase{SlidePhase::Idle};  ///< 当前相位
    qint64 elapsedMs{0};                 ///< 已经过的时间
    qint32 columns{1};                   ///< 波浪跨越的列数（>=1），不是整行宽度
    qint32 firstColumn{0};               ///< 波浪覆盖的首列（绝对列号）
    qsizetype cellCount{0};              ///< 参与动画的格子数（只用于越界下标判断）
    QList<qreal> startOpen;              ///< 退场起点（入场不用）；下标与格子对齐
};

/**
 * @brief ease-out cubic 缓动。
 * @param progress 0..1 的线性进度。
 * @return 缓动后的进度；越界值先夹到 0..1。
 */
qreal easeOutCubic(qreal progress);

/**
 * @brief 某个波浪位置（列）的起始延迟。
 * @param position 波浪位置：0 表示最先起步（入场是最左的已用列，退场是最右的已用列）。
 * @param columns 波浪跨越的列数；< 1 按 1 处理。
 * @return 延迟毫秒：随位置单调不减；固定步长赢下来时最后一列未必用满预算
 *         （列数 ≤ 17 时每列就是 25ms），只有列数多到固定步长超过预算才按预算摊开，
 *         此时最后一列恰好是 `kMaxSlideStaggerMs`。
 * @note 列数不多时按固定的 `kSlideColumnStaggerMs` 步长；列数多时按预算等比摊开，
 *       因此列数再多整段波浪也不会被拖长，同时保持「越靠后的列越晚起步」的连续横扫，
 *       而不是后半个屏幕同时弹出（封顶会造成这种跳变）。
 */
qint64 slideColumnDelayMs(qint32 position, qint32 columns);

/**
 * @brief 某格此刻的可见度。
 * @param state 动画快照。
 * @param index 格子下标（只用于取退场起点；越界按下标无效处理）。
 * @param column 格子所在的绝对列号：先折算成 `firstColumn` 起的相对列，再按相位决定顺序。
 * @return 0（完全隐藏）..1（完全可见）；相位为 Idle 或下标越界时返回 1。
 */
qreal cellSlideVisibility(const SlideWaveState& state, qsizetype index, qint32 column);

/**
 * @brief 整段波浪动画的总时长。
 * @param columns 波浪跨越的列数（= 最后完成的格子所在位置 + 1）。
 * @return 单列时长 + 最后一列的延迟（与逐列可见度同一口径）。
 * @note 列数按**实际用到的列**给：最后一排只有几个图标时按整行宽度算，
 *       会让窗口在全部隐藏之后还空等几百毫秒（期间输入被屏蔽、窗口关不掉）。
 */
qint64 slideTotalMs(qint32 columns);
}  // namespace my_dock::launcher
