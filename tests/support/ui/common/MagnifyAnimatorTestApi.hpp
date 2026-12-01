/**
 * @file   MagnifyAnimatorTestApi.hpp
 * @brief  `ui::MagnifyAnimator` 的测试入口。
 *
 * @details
 * 放大动画器用两根弹簧 + 一个定时器推进，无头用例既不能等真实节拍，也看不到「定时器是否
 * 在跑」「收敛判据用的速度容差是多少」。这些入口收在这里，`MagnifyAnimator.hpp` 只留
 * 前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "MagnifyAnimatorTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "ui/common/MagnifyAnimator.hpp"

namespace my_dock::ui
{
/**
 * @brief 放大动画器的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct MagnifyAnimatorTestApi
{
    /// @brief 动画定时器当前是否在跑。
    static bool ticking(const MagnifyAnimator& animator)
    {
        return animator.m_timer.isActive();
    }

    /**
     * @brief 动画定时器当前的节拍间隔。
     * @param animator 目标动画器。
     * @return 毫秒；默认 5，setFrameIntervalMs() 后为新值（夹到 1–40）。
     */
    static qint32 tickInterval(const MagnifyAnimator& animator)
    {
        return animator.m_timer.interval();
    }

    /**
     * @brief 不依赖真实定时器，按固定 dt 推进若干步。
     * @param animator 目标动画器。
     * @param dtSeconds 每步的秒数。
     * @param steps 步数。
     * @note 只给无头用例做确定性断言用（先 setActive(false) 接管定时器，再手动推进）。
     */
    static void advance(MagnifyAnimator& animator, qreal dtSeconds, qsizetype steps = 1)
    {
        for (qsizetype step = 0; step < steps; ++step)
        {
            animator.advance(dtSeconds);
        }
    }

    /// @brief 光标弹簧实际使用的速度容差（单位 / 秒），等于「位置容差 × 一帧秒数」。
    static qreal cursorSettleVelocity(const MagnifyAnimator& animator)
    {
        Q_UNUSED(animator)
        return MagnifyAnimator::settleVelocityEpsilon(MagnifyAnimator::kCursorSettleEpsilon);
    }

    /// @brief 两根弹簧是否都已收敛（动画器自己的判据，不是 Spring 的默认容差）。
    static bool settled(const MagnifyAnimator& animator)
    {
        return animator.settled();
    }

    /**
     * @brief 替换两根弹簧的配置。
     * @param animator 目标动画器。
     * @param config 弹簧参数。
     * @note 宿主没有这个入口（配置固定用 SpringConfig 的缺省值）；只用于验证异常参数
     *       （例如 damping = 0）下动画器仍能在有限时间内收表、不再发 updated()。
     */
    static void setSpringConfig(MagnifyAnimator& animator, const dock::SpringConfig& config)
    {
        animator.m_config = config;
    }
};
}  // namespace my_dock::ui
