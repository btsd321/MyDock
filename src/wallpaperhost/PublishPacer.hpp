/**
 * @file   PublishPacer.hpp
 * @brief  辅助进程的发帧节拍：按绝对截止时刻排下一拍，误差不累积。
 *
 * @details
 * 截止时刻按固定间隔推进，每拍完成后只等「截止时刻 − 现在」：单拍内的解码 / 回读耗时会被
 * 下一次等待吸收，因此发布间隔不随负载漂移，也不累积误差。已经越过下一个截止时刻（单拍
 * 耗时 ≥ 间隔、机器卡顿、休眠唤醒）时重新对齐到现在，不连发补拍。
 *
 * 间隔优先取「显示器刷新周期的整数倍」：30fps 内容在 120Hz 屏幕上应当是每 4 个刷新周期
 * 一帧（33.333ms）。如果按 `1000/30 = 33` 毫秒整数排，每帧都在 vsync 网格上漂移，画面上
 * 就会周期性地出现一次「3 个周期」的短帧 —— 也就是肉眼看到的微微一顿。
 *
 * 只是算术，不碰定时器：调用方拿着返回值去 `QTimer::start(毫秒)`，因此可以在无进程的用例里单测。
 *
 * @note 只依赖 QtCore 的整型别名。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::wallpaperhost
{
/**
 * @brief 发帧节拍：绝对截止时刻 + 刷新周期整数倍 + 落后对齐。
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

    /**
     * @brief 设置显示器刷新率。
     * @param refreshHz 刷新率（Hz）；0 或负值表示未知，退回按 `maxFps` 排拍。
     * @note 只有刷新率与帧率成整数比时才按刷新周期排拍，否则仍用 `1000/maxFps`。
     */
    void setDisplayRefreshHz(qreal refreshHz);

    /// @brief 当前目标帧率。
    qint32 maxFps() const;

    /// @brief 显示器刷新率（Hz）；0 表示未知。
    qreal displayRefreshHz() const;

    /// @brief 精确的发帧间隔（微秒）：优先取刷新周期的整数倍。
    qint64 intervalUs() const;

    /// @brief 发帧间隔的取整毫秒值（只用于日志与兜底）。
    qint32 intervalMs() const;

    /**
     * @brief 把节拍对齐到当前时间（打开来源 / 恢复播放时调用）。
     * @param nowUs 当前时刻（微秒，同一时钟即可）。
     * @note 对齐后第一个截止时刻是 `nowUs + intervalUs()`。
     */
    void align(qint64 nowUs);

    /// @brief 下一个截止时刻（微秒）。
    qint64 deadlineUs() const;

    /**
     * @brief 一拍完成后推进截止时刻，并给出下一次等待多久。
     * @param nowUs 本拍完成的时刻（微秒）。
     * @return 下一次等待微秒数（至少 1）；已越过下一个截止时刻时按整间隔重新起算。
     * @note 返回值已经把本拍耗时扣掉。
     */
    qint64 waitAfter(qint64 nowUs);

private:
    qint32 m_maxFps{30};     ///< 目标帧率
    qreal m_refreshHz{0.0};  ///< 显示器刷新率（Hz），0 表示未知
    qint64 m_deadlineUs{0};  ///< 下一拍的截止时刻（微秒）
};
}  // namespace my_dock::wallpaperhost
