/**
 * @file   tst_spring.cpp
 * @brief  Spring 单元测试：收敛、dt 夹取、临界阻尼无过冲、吸附判定与非法输入。
 *
 * @details
 * 弹簧积分是纯数学，不依赖窗口与定时器，可在无桌面环境运行。
 * 用例只断言「物理上必然成立」的性质（收敛、不越过 target、非法输入不产生 NaN），
 * 不锁定具体的中间帧数值：参数调整不应该让用例失效。
 * 默认参数取 SpringConfig 的缺省值（刚度 260 / 阻尼比 0.9）。
 */
#include <algorithm>
#include <cmath>

#include <QtTest/QtTest>

#include "dock/Spring.hpp"

using my_dock::dock::springAdvance;
using my_dock::dock::SpringConfig;
using my_dock::dock::springSettled;
using my_dock::dock::springSnap;
using my_dock::dock::SpringValue;

namespace
{
/// 一帧的模拟步长（秒）：取积分器内部的子步长上限，等价于 240fps 驱动。
constexpr qreal kStep = 1.0 / 240.0;

/**
 * @brief 构造一根从 0 出发、目标为 target 的静止弹簧。
 * @param target 目标值。
 * @return 弹簧状态。
 */
SpringValue restingAt(qreal target)
{
    SpringValue value;
    value.value = 0.0;
    value.velocity = 0.0;
    value.target = target;
    return value;
}
}  // namespace

/**
 * @brief Spring 测试夹具。
 */
class SpringTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 反复推进后应精确停在 target 上，并判定为已收敛。
     */
    void advance_convergesToTarget();

    /**
     * @brief 单帧 dt 夹到 0.1 秒：再大的 dt 结果与 0.1 秒完全一致。
     */
    void advance_clampsHugeDt();

    /**
     * @brief dt 为 0 / 负数 / NaN 时状态完全不变；配上非法参数也一样（dt 契约优先）。
     */
    void advance_nonPositiveDt_keepsState();

    /**
     * @brief 极高刚度 + 大 dt 时值必须有限、不发散，并最终收敛（子步长按 ω 收缩）。
     */
    void advance_highStiffnessStaysBounded();

    /**
     * @brief 过阻尼（ζ 远大于 1）时阻尼系数很大，同样必须不发散。
     */
    void advance_highDampingRatioStaysBounded();

    /**
     * @brief 一次推进 0.05s 与 12 次推进 1/240s 结果一致：证明子步拆分本身是对的。
     */
    void advance_substepSplittingIsConsistent();

    /**
     * @brief 阻尼比为 0（无阻尼振荡）时必须直接吸附：否则永远不满足 settled。
     */
    void advance_zeroDamping_snapsAndSettles();

    /**
     * @brief 临界阻尼（damping = 1）全程不越过 target，正向与反向都成立。
     */
    void criticalDamping_neverOvershoots();

    /**
     * @brief 阻尼比 < 1 时应越过 target 再回落（校验 damping 按阻尼比解释）。
     */
    void underDamping_overshoots();

    /**
     * @brief 已经贴在 target 附近时直接吸附：值精确等于 target、速度为 0。
     */
    void advance_snapsWhenClose();

    /**
     * @brief 任意位置的 NaN / inf 都不能留在状态里。
     */
    void nanInputs_stayFinite();

    /**
     * @brief snap 把值对齐到 target 并清零速度；target 非法时保留当前值。
     */
    void snap_alignsAndClearsVelocity();

    /**
     * @brief speed 放大刚度：同样的步数下更接近 target，但不会改变收敛方向。
     */
    void speed_acceleratesConvergence();

    /**
     * @brief 刚度为零时没有弹簧力学：直接吸附，不会带着初速度漂走。
     */
    void zeroStiffness_snapsInsteadOfDrifting();
};

void SpringTest::advance_convergesToTarget()
{
    SpringValue value = restingAt(100.0);
    const SpringConfig config;

    // 2.5 秒（约 4 个阻尼时间常数）足够收敛到吸附容差以内
    for (qsizetype step = 0; step < 600; ++step)
    {
        springAdvance(value, config, kStep);
    }

    QCOMPARE(value.value, 100.0);
    QCOMPARE(value.velocity, 0.0);
    QVERIFY(springSettled(value));
}

void SpringTest::advance_clampsHugeDt()
{
    const SpringConfig config;
    SpringValue clamped = restingAt(100.0);
    SpringValue huge = restingAt(100.0);

    springAdvance(clamped, config, 0.1);
    springAdvance(huge, config, 5.0);

    // 两者都应只结算 0.1 秒：位置与速度逐位相同
    QCOMPARE(huge.value, clamped.value);
    QCOMPARE(huge.velocity, clamped.velocity);
    QVERIFY(std::isfinite(huge.value));
    QVERIFY(huge.value < 100.0);
}

void SpringTest::advance_nonPositiveDt_keepsState()
{
    const SpringConfig config;
    SpringValue value = restingAt(100.0);
    value.velocity = 3.0;

    springAdvance(value, config, 0.0);
    QCOMPARE(value.value, 0.0);
    QCOMPARE(value.velocity, 3.0);

    springAdvance(value, config, -0.5);
    QCOMPARE(value.value, 0.0);
    QCOMPARE(value.velocity, 3.0);

    springAdvance(value, config, std::nan(""));
    QCOMPARE(value.value, 0.0);
    QCOMPARE(value.velocity, 3.0);

    // dt 契约优先：即便参数非法（刚度 NaN → 平时会走吸附分支），dt <= 0 时也必须一动不动
    SpringConfig broken;
    broken.stiffness = std::nan("");
    springAdvance(value, broken, 0.0);
    QCOMPARE(value.value, 0.0);
    QCOMPARE(value.velocity, 3.0);
    QCOMPARE(value.target, 100.0);
}

void SpringTest::advance_highStiffnessStaysBounded()
{
    // 刚度 1e9 × speed 5 → ω ≈ 1.6e5。若只按 dt 拆子步长，c·h 会是 1e3 量级，
    // 阻尼项 (1 - c·h) 变成大幅度负数，速度反号后逐帧放大到 inf
    SpringConfig config;
    config.stiffness = 1e9;
    config.speed = 5.0;

    SpringValue value = restingAt(100.0);
    for (qsizetype frame = 0; frame < 50; ++frame)
    {
        springAdvance(value, config, 0.1);
        QVERIFY2(std::isfinite(value.value), "high stiffness must not diverge");
        QVERIFY2(std::isfinite(value.velocity), "high stiffness must not diverge");
        QVERIFY2(qAbs(value.value) <= 1e6, "high stiffness must not explode");
    }

    // 刚度这么大其实一帧内就收敛了：最终必须停在目标上
    QCOMPARE(value.value, 100.0);
    QCOMPARE(value.velocity, 0.0);
    QVERIFY(springSettled(value));
}

void SpringTest::advance_highDampingRatioStaysBounded()
{
    // ζ = 0.9 但 ω 被 speed 抬到约 322：c = 2ζω ≈ 580，旧实现 h = 1/240 → c·h ≈ 2.4，
    // 阻尼项翻成负值后每步放大约 1.4 倍，240 步就能把值推到 1e30 量级
    SpringConfig config;
    config.speed = 20.0;

    SpringValue value = restingAt(100.0);
    for (qsizetype step = 0; step < 240; ++step)
    {
        springAdvance(value, config, kStep);
        QVERIFY2(std::isfinite(value.value), "large damping coefficient must not diverge");
        QVERIFY2(qAbs(value.value) <= 1e3, "large damping coefficient must not explode");
    }

    // 高刚度高阻尼的弹簧衰减极快：一个节拍量级内就该收敛
    QCOMPARE(value.value, 100.0);
    QVERIFY(springSettled(value));
}

void SpringTest::advance_substepSplittingIsConsistent()
{
    // 常规配置下子步长就是 1/240：一次 0.05s 与 12 次 1/240s 必须走出同一条轨迹，
    // 这条断言锁住「dt 拆分只影响步数、不影响物理」
    const SpringConfig config;

    SpringValue single = restingAt(100.0);
    springAdvance(single, config, 0.05);

    SpringValue chunked = restingAt(100.0);
    for (qsizetype step = 0; step < 12; ++step)
    {
        springAdvance(chunked, config, kStep);
    }

    QVERIFY2(qAbs(single.value - chunked.value) <= 1e-6,
             "one 0.05s step must match twelve 1/240s steps");
    QVERIFY2(qAbs(single.velocity - chunked.velocity) <= 1e-6, "velocity must match as well");
}

void SpringTest::advance_zeroDamping_snapsAndSettles()
{
    // ζ = 0 是无阻尼振荡：永远不会衰减到 settled，动画器会带着 5ms 定时器常驻。
    // 契约上按「直接吸附」处理，保证有限时间内一定收敛
    SpringConfig config;
    config.damping = 0.0;

    SpringValue value = restingAt(100.0);
    value.velocity = 40.0;
    springAdvance(value, config, kStep);

    QCOMPARE(value.value, 100.0);
    QCOMPARE(value.velocity, 0.0);
    QVERIFY(springSettled(value));

    // 负阻尼（会自激放大）同样按无阻尼处理
    config.damping = -3.0;
    SpringValue negative = restingAt(-50.0);
    springAdvance(negative, config, kStep);
    QCOMPARE(negative.value, -50.0);
    QCOMPARE(negative.velocity, 0.0);
    QVERIFY(springSettled(negative));
}

void SpringTest::criticalDamping_neverOvershoots()
{
    SpringConfig config;
    config.damping = 1.0;

    // 正向：不允许越过 100
    SpringValue up = restingAt(100.0);
    for (qsizetype step = 0; step < 1200; ++step)
    {
        springAdvance(up, config, kStep);
        QVERIFY2(up.value <= 100.0 + 1e-9, "critically damped spring must not overshoot upward");
    }
    QCOMPARE(up.value, 100.0);

    // 反向：不允许越过 -100
    SpringValue down = restingAt(-100.0);
    for (qsizetype step = 0; step < 1200; ++step)
    {
        springAdvance(down, config, kStep);
        QVERIFY2(down.value >= -100.0 - 1e-9,
                 "critically damped spring must not overshoot downward");
    }
    QCOMPARE(down.value, -100.0);
}

void SpringTest::underDamping_overshoots()
{
    SpringConfig config;
    config.damping = 0.2;

    SpringValue value = restingAt(100.0);
    qreal maximum = value.value;
    for (qsizetype step = 0; step < 1200; ++step)
    {
        springAdvance(value, config, kStep);
        maximum = std::max(maximum, value.value);
    }

    // 阻尼比 0.2 的过冲量约 53%：明显越过目标才说明 damping 被当成阻尼比用
    QVERIFY2(maximum > 100.0 + 1.0, "under-damped spring must overshoot the target");
    QCOMPARE(value.value, 100.0);
}

void SpringTest::advance_snapsWhenClose()
{
    const SpringConfig config;
    SpringValue value;
    value.value = 99.9995;
    value.target = 100.0;
    value.velocity = 0.0;

    springAdvance(value, config, kStep);

    QCOMPARE(value.value, 100.0);
    QCOMPARE(value.velocity, 0.0);
    QVERIFY(springSettled(value));
}

void SpringTest::nanInputs_stayFinite()
{
    const SpringConfig config;

    // 值 / 速度 / 目标全是 NaN
    SpringValue value;
    value.value = std::nan("");
    value.velocity = std::nan("");
    value.target = std::nan("");
    springAdvance(value, config, kStep);
    QVERIFY(std::isfinite(value.value));
    QVERIFY(std::isfinite(value.velocity));
    QVERIFY(std::isfinite(value.target));
    // 归一后的状态是「0 → 0、速度 0」：直接收敛，不会留下半吊子的 NaN 状态
    QVERIFY(springSettled(value));

    // 参数本身非法：不产生 NaN，也不崩溃
    SpringConfig broken;
    broken.stiffness = std::nan("");
    broken.damping = std::nan("");
    broken.speed = std::nan("");
    SpringValue second = restingAt(50.0);
    springAdvance(second, broken, kStep);
    QVERIFY(std::isfinite(second.value));
    QVERIFY(std::isfinite(second.velocity));

    // 容差传 NaN：判据按 0 处理，不抛异常
    SpringValue third = restingAt(10.0);
    springSnap(third);
    QVERIFY(springSettled(third, std::nan(""), std::nan("")));
}

void SpringTest::snap_alignsAndClearsVelocity()
{
    SpringValue value;
    value.value = 5.0;
    value.velocity = -7.0;
    value.target = 10.0;
    springSnap(value);
    QCOMPARE(value.value, 10.0);
    QCOMPARE(value.velocity, 0.0);

    // target 非法：保留当前值，只清零速度
    value.target = std::nan("");
    value.velocity = 2.0;
    springSnap(value);
    QCOMPARE(value.value, 10.0);
    QCOMPARE(value.velocity, 0.0);

    // 值与目标都非法：落到确定的 0，不留 NaN
    value.value = std::nan("");
    springSnap(value);
    QCOMPARE(value.value, 0.0);
}

void SpringTest::speed_acceleratesConvergence()
{
    SpringConfig slow;
    slow.speed = 1.0;
    SpringConfig fast;
    fast.speed = 2.0;

    SpringValue slowValue = restingAt(100.0);
    SpringValue fastValue = restingAt(100.0);
    // 只推进 0.125 秒：两者都还没收敛，速度快的一定更接近目标
    for (qsizetype step = 0; step < 30; ++step)
    {
        springAdvance(slowValue, slow, kStep);
        springAdvance(fastValue, fast, kStep);
    }

    QVERIFY2(fastValue.value > slowValue.value, "higher speed must converge faster");
    QVERIFY(fastValue.value < 100.0);
}

void SpringTest::zeroStiffness_snapsInsteadOfDrifting()
{
    SpringConfig config;
    config.stiffness = 0.0;

    SpringValue value = restingAt(100.0);
    value.velocity = 40.0;
    springAdvance(value, config, kStep);

    // 没有刚度就没有回复力：直接吸附，不允许带着初速度一直漂
    QCOMPARE(value.value, 100.0);
    QCOMPARE(value.velocity, 0.0);
}

QTEST_GUILESS_MAIN(SpringTest)

#include "tst_spring.moc"
