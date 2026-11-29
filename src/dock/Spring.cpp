/**
 * @file   Spring.cpp
 * @brief  弹簧积分的实现：半隐式欧拉 + ω/ζ 感知的子步长 + 临界阻尼无过冲保证。
 *
 * @details
 * 每帧的推进顺序：
 * 1. dt 契约先行：dt 夹到 [0, 0.1] 秒，`dt <= 0`（含 NaN）直接返回，**完全不动状态**；
 * 2. 归一非有限的状态与参数；
 * 3. 无刚度、无阻尼这两类「永远不会正常收敛」的参数直接吸附；
 * 4. 子步长同时受 `1/240 s`、`ω·h <= kMaxOmegaStep`、`c·h <= kMaxDampingStep` 三个约束，
 *    逐段积分到目标附近吸附。
 * 选择半隐式欧拉（先更新速度、再用新速度更新位置）而不是显式欧拉：显式欧拉在高刚度下
 * 会把能量越积越多，弹簧会持续放大抖动，而半隐式版本在同样步长下稳定得多。
 *
 * @note 该文件不含定时器与 Qt 事件循环依赖，可无 GUI 单测。
 */
#include <algorithm>
#include <cmath>

#include "dock/Spring.hpp"

namespace my_dock::dock
{
namespace
{
/// 单帧允许的最大积分时长（秒）：再长的 dt 也按它算，卡顿后不会一帧跳完整个动画。
constexpr qreal kMaxFrameSeconds = 0.1;

/// 子步长上限（秒）：常规配置按 240Hz 积分，让「一次推进 0.05s」与「12 次推进 1/240s」
/// 走同一条子步长，两条路径的结果可以互相校验。
constexpr qreal kMaxSubstepSeconds = 1.0 / 240.0;

/// 单个子步允许的 ω·h：阻尼项 (1 - c·h) 在 c·h >= 1 时变负，速度会反号并逐帧放大，
/// 因此高刚度必须按 ω 缩小步长——只按 dt 拆步长根本拦不住 stiffness=1e9 这类配置。
constexpr qreal kMaxOmegaStep = 0.1;

/// 单个子步允许的 c·h（c = 2ζω）：过阻尼（ζ 很大）时 c 远大于 ω，
/// 只看 ω·h 会漏掉这一条，同样会让阻尼项越过 1。
constexpr qreal kMaxDampingStep = 0.25;

/// 子步数硬上限：超过它就说明刚度大到一帧内必然收敛，直接吸附，
/// 既不会让积分循环失控，也避免把巨大步数转成 qsizetype 时的溢出。
constexpr qreal kMaxSubsteps = 1e6;

/// 阻尼比下限：0 < ζ < 它时抬到它，保证衰减时间常数有上界（ζ 极小等于永不收敛）。
/// 注意 ζ <= 0 不在此列——那是无阻尼振荡，直接吸附（见 springAdvance）。
constexpr qreal kMinDampingRatio = 0.05;

/**
 * @brief 把非有限的容差归一到非负有限值。
 * @param value    原始容差。
 * @param fallback 非有限时的取值。
 * @return 非负的有限容差。
 */
qreal sanitizeTolerance(qreal value, qreal fallback)
{
    if (!std::isfinite(value))
    {
        return fallback;
    }
    return std::abs(value);
}
}  // namespace

void springSnap(SpringValue& value)
{
    if (std::isfinite(value.target))
    {
        value.value = value.target;
    }
    else if (!std::isfinite(value.value))
    {
        // 两边都不是有限值时给一个确定值：NaN 一旦留在状态里，后面每一帧都算不出来
        value.value = 0.0;
    }
    value.velocity = 0.0;
}

bool springSettled(const SpringValue& value, qreal positionEpsilon, qreal velocityEpsilon)
{
    if (!std::isfinite(value.value) || !std::isfinite(value.velocity) ||
        !std::isfinite(value.target))
    {
        return false;
    }
    const qreal positionTolerance = sanitizeTolerance(positionEpsilon, 0.0);
    const qreal velocityTolerance = sanitizeTolerance(velocityEpsilon, 0.0);
    return std::abs(value.target - value.value) <= positionTolerance &&
           std::abs(value.velocity) <= velocityTolerance;
}

void springAdvance(SpringValue& value, const SpringConfig& config, qreal dtSeconds)
{
    // dt 契约优先：dt <= 0 或非有限时什么都不做——宿主要用零步长探测状态，
    // 不能在这一步顺手把「非法参数 → 吸附」的副作用也做掉
    const qreal frameSeconds =
        std::isfinite(dtSeconds) ? std::clamp<qreal>(dtSeconds, 0.0, kMaxFrameSeconds) : 0.0;
    if (frameSeconds <= 0.0)
    {
        return;
    }

    // 归一非有限状态：NaN 一旦进入积分会污染之后每一帧，渲染层拿到就是乱跳的几何
    if (!std::isfinite(value.value))
    {
        value.value = 0.0;
    }
    if (!std::isfinite(value.velocity))
    {
        value.velocity = 0.0;
    }
    if (!std::isfinite(value.target))
    {
        value.target = value.value;
    }

    // 参数归一：stiffness / speed 非有限时按「没有弹簧」「不加倍速」处理；
    // damping 非有限时按临界阻尼，负值留给下面的无阻尼分支
    const qreal stiffness =
        std::isfinite(config.stiffness) ? std::max<qreal>(0.0, config.stiffness) : 0.0;
    const qreal damping = std::isfinite(config.damping) ? config.damping : 1.0;
    const qreal speed = (std::isfinite(config.speed) && config.speed > 0.0) ? config.speed : 1.0;
    const qreal effectiveStiffness = stiffness * speed * speed;

    // 刚度为零等于没有弹簧：吸附掉，否则会带着初速度永远漂下去
    if (!(effectiveStiffness > 0.0) || !std::isfinite(effectiveStiffness))
    {
        springSnap(value);
        return;
    }

    // 无阻尼（ζ <= 0）是永不衰减的振荡，动画器会永远等不到 settled、5ms 定时器常驻。
    // 这里直接吸附而不是把它抬成小正阻尼比：ζ = 0.05 的衰减时间常数约 1.2s，
    // 动画尾巴会拖到 7~10 秒，比「瞬间到位」更糟
    if (!(damping > 0.0))
    {
        springSnap(value);
        return;
    }
    // 极小的正阻尼比抬到下限：保证衰减速度有下界，收敛时间有上界
    const qreal dampingRatio = std::max(damping, kMinDampingRatio);

    const qreal omega = std::sqrt(effectiveStiffness);
    // 阻尼比按 1.0 = 临界阻尼解释，因此阻尼系数 c = 2 * ζ * ω
    const qreal dampingCoefficient = 2.0 * dampingRatio * omega;

    // 子步长取三个约束里最小的那个：常规配置由 1/240 决定，刚度或阻尼大到一定程度后
    // 由 ω·h / c·h 决定——这正是「刚度再大也不发散」真正成立的地方
    const qreal stepByOmega = kMaxOmegaStep / omega;
    const qreal stepByDamping = kMaxDampingStep / dampingCoefficient;
    const qreal maxStepSeconds = std::min({kMaxSubstepSeconds, stepByOmega, stepByDamping});

    const qreal rawSteps = std::ceil(frameSeconds / maxStepSeconds);
    // 刚度大到需要海量子步：一帧内必然收敛，直接吸附（也拦住非有限步数与转换溢出）
    if (!std::isfinite(rawSteps) || rawSteps > kMaxSubsteps)
    {
        springSnap(value);
        return;
    }
    const qsizetype steps = std::max<qsizetype>(1, static_cast<qsizetype>(rawSteps));
    const qreal stepSeconds = frameSeconds / static_cast<qreal>(steps);

    qreal current = value.value;
    qreal velocity = value.velocity;
    for (qsizetype step = 0; step < steps; ++step)
    {
        const qreal error = current - value.target;
        velocity += (-effectiveStiffness * error - dampingCoefficient * velocity) * stepSeconds;
        current += velocity * stepSeconds;

        // 阻尼比 >= 1 的连续解不会越过目标；离散积分残留的少量越界残差在这里消掉，
        // 保证「临界阻尼无过冲」在离散实现里也成立
        const qreal nextError = current - value.target;
        if (dampingRatio >= 1.0 && error * nextError < 0.0)
        {
            current = value.target;
            velocity = 0.0;
            break;
        }

        // 已经贴在目标附近：对齐并停住，避免残留的亚像素抖动让动画器一直占着定时器
        const SpringValue probe{current, velocity, value.target};
        if (springSettled(probe))
        {
            current = value.target;
            velocity = 0.0;
            break;
        }
    }

    value.value = current;
    value.velocity = velocity;
}
}  // namespace my_dock::dock
