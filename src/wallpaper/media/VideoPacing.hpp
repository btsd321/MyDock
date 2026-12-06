/**
 * @file   VideoPacing.hpp
 * @brief  视频出帧的节奏决策：一拍推进到墙钟位置，但只回读一帧。
 *
 * @details
 * 启动台视频壁纸按「墙钟位置」取帧。60fps 素材、30fps 输出时，一拍要跨过两帧；如果对
 * 每一帧都做缩放 + 回读（4K 一帧约 11~22 ms），一拍就会吃掉大半预算，一旦某次回读变慢，
 * 解码位置落后于墙钟，下一拍又要跨更多帧 —— 成本随追赶增长，最终锁死在「每拍解满上限、
 * 帧率掉到个位数」。因此把「推进到哪里」与「回读哪一帧」拆开：
 *
 * - 推进（`advance()`）只解码，实测 0.24 ms/帧，跨 8 帧也只要 2 ms；
 * - 回读（`takePending()`）只做一次，成本固定。
 *
 * 本类是这套决策的纯逻辑部分（只用 Qt 的整型别名，不依赖 FFmpeg 与 Qt GUI / 多媒体层），
 * 便于单测复现「回读变慢」的退化场景。
 *
 * @note 单位统一为毫秒；位置是「已解码帧的累计时长」，不是帧号。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::wallpaper::media
{
/// 一拍最多推进的解码帧数：只是解码次数，**不是**回读次数。
inline constexpr qint32 kMaxAdvanceFramesPerTick = 8;

/// 解码位置落后墙钟超过这个毫秒数时直接对齐到墙钟，不再逐帧追赶。
inline constexpr qint64 kMaxVideoLagMs = 1000;

/**
 * @brief 视频出帧的节奏状态机。
 */
class VideoPacing
{
public:
    /// @brief 从位置 0 开始。
    VideoPacing() = default;

    /// @brief 回到位置 0（换来源时调用）。
    void reset();

    /// @brief 当前解码位置（已解码帧的累计时长，毫秒）。
    qint64 positionMs() const;

    /**
     * @brief 本拍是否还需要再推进一帧。
     * @param targetMs 本拍应播到的墙钟位置。
     * @param advancedThisTick 本拍已经推进的帧数。
     * @return 位置还没**超过**目标、且没超过单拍上限时返回 true。
     * @note 判据是 `位置 <= 目标`：两者相等时仍要推进一帧 —— 当前这一帧只覆盖到
     *       `位置`，要到「下一帧的起点」才算追平目标时刻。
     */
    bool shouldAdvance(qint64 targetMs, qint32 advancedThisTick) const;

    /**
     * @brief 记录推进了一帧。
     * @param durationMs 该帧的显示时长（非正值按 1 计）。
     */
    void onAdvanced(qint64 durationMs);

    /**
     * @brief 落后是否已经超过容差。
     * @param targetMs 墙钟位置。
     * @return `位置 + kMaxVideoLagMs < 目标` 时返回 true。
     */
    bool shouldResync(qint64 targetMs) const;

    /**
     * @brief 直接把位置对齐到墙钟位置（丢帧但不慢放）。
     * @param targetMs 墙钟位置。
     */
    void resyncTo(qint64 targetMs);

private:
    qint64 m_positionMs{0};  ///< 已解码帧的累计时长
};
}  // namespace my_dock::wallpaper::media
