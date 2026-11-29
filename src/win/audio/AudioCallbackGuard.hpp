/**
 * @file   AudioCallbackGuard.hpp
 * @brief  音频帧回调的「在途计数」守卫：保证 stop() 返回后没有回调仍在执行。
 *
 * @details
 * 光靠「进入回调前看一眼使能标志」有竞态：采集线程可能刚判断完使能，`requestStop()`
 * 就把使能置了 0 并返回，于是 `stop()` 返回之后还有一次回调在执行。这里用计数 +
 * 条件变量补上这段竞态窗口：
 * - 回调开始前 `tryBegin()`（同时检查使能），结束时 `end()`；
 * - `stop()` 先 `disable()`，再 `waitForIdle()`，等到在途计数归零才认为「真的停了」。
 *
 * 拆成独立编译单元的原因：`AudioLoopbackWorker.cpp` 已经接近 `docs/cpp-typle.md` 的
 * 600 行拆分线，而这个守卫与 WASAPI、COM 完全无关，本来就该独立。
 *
 * @note 只在采集线程与调用 `stop()` 的线程之间共享，内部自带互斥量，可跨线程使用。
 *       它不依赖 windows.h，因此可以在没有音频设备的机器上直接单测。
 *
 * @warning 所有方法都可能阻塞在互斥量上；不要在 `tryBegin()` 与 `end()` 之间做长耗时操作，
 *          否则 `stop()` 的等待会被拖长（超过 1 秒就会记一条诊断）。
 */
#pragma once

#include <QMutex>
#include <QWaitCondition>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief 回调守卫：统计在途回调数量，并提供「禁用 + 等在途归零」两个原语。
 */
class AudioCallbackGuard
{
public:
    /**
     * @brief 尝试进入一次回调。
     * @return 已禁用返回 false；否则在途计数加一并返回 true。
     */
    bool tryBegin();

    /**
     * @brief 退出一次回调，计数归零时唤醒等待者。
     */
    void end();

    /**
     * @brief 关闭使能：此后 `tryBegin()` 一律返回 false。
     */
    void disable();

    /**
     * @brief 等待在途回调全部退出。
     * @param timeoutMs 最长等待毫秒数。
     * @return 等待结束时没有在途回调返回 true；超时返回 false。
     */
    bool waitForIdle(qint32 timeoutMs);

private:
    QMutex m_mutex;         ///< 保护计数与使能标志
    QWaitCondition m_idle;  ///< 在途计数归零时唤醒等待者
    qint32 m_inFlight{0};   ///< 正在执行的回调数量
    bool m_enabled{true};   ///< 是否允许开始新的回调
};
}  // namespace my_dock::win
