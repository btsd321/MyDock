/**
 * @file   PublishPacer.hpp
 * @brief  辅助进程的发帧节拍：按绝对截止时刻排下一拍，误差不累积。
 *
 * @details
 * 现场实测（2026-12-06）：`QTimer` 以固定间隔重复触发时，发布间隔在 32~61ms 之间抖动
 * （52% 落在 32~34ms，长尾到 40~61ms，中间还夹着 25~31ms 的补偿）。dock 侧即使改成
 * 「收到通知就取帧」，抖动的发布节奏仍会让画面忽快忽慢。
 *
 * 本类把「下一拍什么时候到」改成绝对时刻：截止时刻按固定间隔推进，每次出帧完成后只等
 * 「截止时刻 − 现在」，因此单拍内的耗时会被下一拍的等待吸收，误差不累积。落后超过一整拍
 * （机器卡顿、休眠唤醒）时重新对齐到现在，避免连发补拍。
 *
 * 只是算术，不碰定时器：调用方拿着返回值去 `QTimer::start(ms)`，因此可以在无进程的用例里单测。
 *
 * @note 只依赖 QtCore 的整型别名。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::wallpaperhost
{
/**
 * @brief 发帧节拍：绝对截止时刻 + 落后对齐。
 */
class PublishPacer
{
public:
    /**
     * @brief 构造节拍器。
     * @param maxFps 目标帧率（至少 1）。
     */
    explicit PublishPacer(qint32 maxFps = 30);

    /**
     * @brief 改目标帧率。
     * @param maxFps 目标帧率（至少 1）。
     */
    void setMaxFps(qint32 maxFps);

    /// @brief 当前目标帧率。
    qint32 maxFps() const;

    /// @brief 标称帧间隔（毫秒，`1000 / maxFps`，至少 1）。
    qint32 intervalMs() const;

    /**
     * @brief 把节拍对齐到当前时间（打开来源 / 恢复播放时调用）。
     * @param nowMs 当前时刻（毫秒，同一时钟即可）。
     * @note 对齐后第一个截止时刻是 `nowMs + intervalMs()`；随后按间隔逐个推进。
     */
    void align(qint64 nowMs);

    /// @brief 下一个截止时刻（毫秒），即「上一拍计划到达的时刻 + 间隔」。
    qint64 deadlineMs() const;

    /**
     * @brief 一拍完成后推进截止时刻，并给出下一次等待多久。
     * @param nowMs 本拍完成的时刻（毫秒）。
     * @return 下一次等待毫秒数（至少 1）；落后超过一整拍时按整间隔重新起算。
     * @note 返回值已经把本拍耗时扣掉：处理花了 20ms，下一次就只等「间隔 − 20」。
     */
    qint32 waitAfter(qint64 nowMs);

private:
    qint32 m_maxFps{30};      ///< 目标帧率
    qint64 m_deadlineMs{0};   ///< 下一拍的截止时刻
};
}  // namespace my_dock::wallpaperhost
