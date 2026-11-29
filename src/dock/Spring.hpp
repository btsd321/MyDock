/**
 * @file   Spring.hpp
 * @brief  纯逻辑的弹簧积分：给放大动画提供「位置 + 速度」的平滑过渡。
 *
 * @details
 * 半隐式欧拉求解阻尼弹簧：
 * @code
 * k = stiffness * speed^2          // 有效刚度，speed 只影响快慢不影响阻尼比
 * c = 2 * damping * sqrt(k)        // damping 按阻尼比解释：1.0 为临界阻尼
 * v += (-k * (value - target) - c * v) * dt
 * value += v * dt
 * @endcode
 * 单帧 dt 夹到 [0, 0.1] 秒，内部再拆成子步长逐段积分：子步长同时受「不超过 1/240 秒」、
 * 「ω·h <= 0.1」、「c·h <= 0.25」三个约束，因此高刚度 / 过阻尼配置也不会让阻尼项变负而发散。
 * 卡顿一帧（甚至断点暂停后一次冲进来 2 秒）时不会一步跨过整个动画，也不会数值爆炸。
 *
 * @note
 * - 纯数学，不依赖 QObject / 定时器，可无 GUI 单测；定时器由 ui::MagnifyAnimator 负责。
 * - 没有任何堆分配，可在绘制前的动画帧里每 5ms 调用。
 * - 非有限输入（NaN / inf）不会传染：dt 合法时入口先归一成有限值，避免一帧 NaN 之后几何全乱。
 * - 参数约定：`stiffness` 非有限按 0（没有弹簧 → 吸附）、负值按 0；`speed` 非有限或 <= 0 按 1
 *   （有效刚度 = stiffness × speed²）；`damping` 非有限按 1.0（临界阻尼）、`<= 0` 视为无阻尼振荡
 *   （永不收敛）→ 直接吸附、`0 < damping < 0.05` 抬到 0.05（保证衰减有下界）。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::dock
{
/**
 * @brief 一根弹簧的当前状态。
 */
struct SpringValue
{
    qreal value{0.0};     ///< 当前值（像素，或 0..1 的强度）
    qreal velocity{0.0};  ///< 当前速度，单位「值 / 秒」
    qreal target{0.0};    ///< 目标值
};

/**
 * @brief 弹簧参数。
 */
struct SpringConfig
{
    qreal stiffness{260.0};  ///< 刚度（1/s²）：越大越快，起停都更急；非有限或负值按 0（吸附）
    qreal damping{0.9};      ///< 阻尼比：1.0 临界阻尼（无过冲），<1 会越过目标；
                             ///< 非有限按 1.0，<= 0 视为无阻尼振荡（直接吸附），
                             ///< 0 < damping < 0.05 抬到 0.05
    qreal speed{1.0};        ///< 快慢倍率：内部按 stiffness * speed² 折算，阻尼比保持不变；
                             ///< 非有限或 <= 0 按 1
};

/// 判定「已吸附」的默认位置容差（与 SpringValue::value 同单位）。
constexpr qreal kSpringSettlePositionEpsilon = 1e-3;

/// 判定「已吸附」的默认速度容差（值 / 秒）：再走一帧也看不出位移。
constexpr qreal kSpringSettleVelocityEpsilon = 1e-2;

/**
 * @brief 推进弹簧一个时间片。
 * @param value     被推进的弹簧状态（就地修改 value / velocity）。
 * @param config    弹簧参数；无刚度、无阻尼这类永不正常收敛的参数按「直接吸附」处理。
 * @param dtSeconds 距上一帧的秒数；夹到 [0, 0.1]，`dt <= 0` 或非有限时**完全不动状态**
 *                  （不会顺手做「非法参数 → 吸附」的副作用）。
 * @note 子步长同时受 `1/240 s`、`ω·h <= 0.1`、`c·h <= 0.25` 约束，因此刚度或阻尼比再大
 *       也不会让阻尼项变负、速度反号导致发散；子步数超过 1e6（一帧内必然收敛的刚度）
 *       时直接吸附。
 * @note 到达 target 附近（位置与速度都小于约 1e-3 / 1e-2）时直接对齐并清零速度，
 *       供动画器据此停表。
 * @note 阻尼比 >= 1 时保证不越过 target：连续解本身无过冲，离散积分残留的 <3% 越界残差
 *       在这里按「越界即吸附」消掉。
 */
void springAdvance(SpringValue& value, const SpringConfig& config, qreal dtSeconds);

/**
 * @brief 立即把弹簧对齐到 target 并清零速度。
 * @param value 被对齐的弹簧状态。
 * @note target 非有限时保留当前值（只清零速度）：把 NaN 抄进 value 会让后续整条动画失效。
 */
void springSnap(SpringValue& value);

/**
 * @brief 判断弹簧是否已经停在目标上。
 * @param value           弹簧状态。
 * @param positionEpsilon 位置容差；传 NaN 时按 0 处理。
 * @param velocityEpsilon 速度容差；传 NaN 时按 0 处理。
 * @return 位置与速度都在容差内返回 true；任何非有限状态返回 false。
 * @note 调用方可以按自己的值域给容差：像素域与 0..1 强度域对「已收敛」的要求不同。
 */
bool springSettled(const SpringValue& value, qreal positionEpsilon = kSpringSettlePositionEpsilon,
                   qreal velocityEpsilon = kSpringSettleVelocityEpsilon);
}  // namespace my_dock::dock
