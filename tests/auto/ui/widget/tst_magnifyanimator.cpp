/**
 * @file   tst_magnifyanimator.cpp
 * @brief  MagnifyAnimator 用例：真定时器收敛、snapTo 对齐、停用后冻结、确定性推进。
 *
 * @details
 * 动画器本身不画东西，只维护两根弹簧，因此本用例放到 widget 层：
 * 用 QTEST_MAIN 提供事件循环（QTRY_* 要让 5ms 精确定时器真的跑起来），
 * 不需要显示器（helper 注入无头平台）。
 * 两条断言路线互补：
 * - 真定时器：QTRY_VERIFY_WITH_TIMEOUT 等它收敛，再确认定时器自己停了；
 * - 确定性：setActive(false) 接管定时器后用 advanceForTesting 按固定 dt 推进，
 *   用精确值验证「推进到目标、之后不再变化」。
 */
#include <QtTest>
#include <cmath>

#include "ui/common/MagnifyAnimator.hpp"
#include "ui/common/MagnifyAnimatorTestApi.hpp"

using my_dock::ui::MagnifyAnimator;
using my_dock::ui::MagnifyAnimatorTestApi;

/**
 * @brief MagnifyAnimator 测试夹具。
 */
class MagnifyAnimatorTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief setAmount(1) 在有限时间内收敛到 1，且定时器随后自行停掉。
     */
    void amount_reachesOneAndStopsTimer();

    /**
     * @brief setCursor 平滑追赶目标（不是瞬移），最终精确落在目标上。
     */
    void cursor_smoothsThenLandsOnTarget();

    /**
     * @brief snapTo 立即对齐且不启表，用于显示 / 隐藏的首帧。
     */
    void snapTo_alignsImmediately();

    /**
     * @brief setActive(false) 停表后值冻结；重新启用后继续收敛。
     */
    void setActiveFalse_freezesValue();

    /**
     * @brief 固定 dt 推进：收敛到目标后不再产生新值、不再发 updated()。
     */
    void fixedSteps_convergeAndThenStop();

    /**
     * @brief 强度越界被夹到 [0, 1]。
     */
    void setAmount_clampsToUnitRange();

    /**
     * @brief 光标被夹到宿主给定的主轴区间。
     */
    void setCursor_clampsToHostRange();

    /**
     * @brief 弹簧静止时的亚像素抖动直接吸附，不启动定时器。
     */
    void smallJitter_snapsWithoutTicking();

    /**
     * @brief 吸附判定的速度容差必须按「位置容差 / 一帧秒数」算（写成乘会紧 3600 倍）。
     */
    void settleVelocity_usesFrameSeconds();

    /**
     * @brief 光标弹簧在有限的帧数内收敛（收表时机受速度容差方向影响）。
     */
    void cursorSettlesWithinBoundedFrames();

    /**
     * @brief 弹簧配成无阻尼（damping = 0）时也要有限时间内收表、不再发 updated()。
     */
    void zeroDamping_settlesAndStopsEmitting();

    /**
     * @brief 真实的 5ms 定时器会发出 updated()。
     */
    void updated_emittedWhileAnimating();

    /**
     * @brief setFrameIntervalMs() 修改节拍并夹到 1–40ms（0 会让定时器空转）。
     */
    void frameInterval_clampsAndApplies();
};

void MagnifyAnimatorTest::frameInterval_clampsAndApplies()
{
    MagnifyAnimator animator;
    QCOMPARE(MagnifyAnimatorTestApi::tickInterval(animator), qint32{5});

    // 四档帧率对应的节拍原样生效
    animator.setFrameIntervalMs(33);
    QCOMPARE(MagnifyAnimatorTestApi::tickInterval(animator), qint32{33});
    animator.setFrameIntervalMs(8);
    QCOMPARE(MagnifyAnimatorTestApi::tickInterval(animator), qint32{8});

    // 越界值夹到 1–40：0 会让 QTimer 空转，过大则放大过程一顿一顿
    animator.setFrameIntervalMs(0);
    QCOMPARE(MagnifyAnimatorTestApi::tickInterval(animator), qint32{1});
    animator.setFrameIntervalMs(1000);
    QCOMPARE(MagnifyAnimatorTestApi::tickInterval(animator), qint32{40});
}

void MagnifyAnimatorTest::amount_reachesOneAndStopsTimer()
{
    MagnifyAnimator animator;
    QCOMPARE(animator.amount(), 0.0);

    animator.setAmount(1.0);
    QVERIFY2(MagnifyAnimatorTestApi::ticking(animator), "setAmount must start the timer");

    QTRY_VERIFY_WITH_TIMEOUT(animator.amount() > 0.9, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!MagnifyAnimatorTestApi::ticking(animator), 3000);
    // 收尾一帧直接吸附到目标值，不留 0.998 这种残差
    QCOMPARE(animator.amount(), 1.0);

    // 回落到 0 同样要能收敛
    animator.setAmount(0.0);
    QVERIFY(MagnifyAnimatorTestApi::ticking(animator));
    QTRY_VERIFY_WITH_TIMEOUT(!MagnifyAnimatorTestApi::ticking(animator), 3000);
    QCOMPARE(animator.amount(), 0.0);
}

void MagnifyAnimatorTest::cursor_smoothsThenLandsOnTarget()
{
    MagnifyAnimator animator;
    animator.snapTo(0.0, 1.0);

    animator.setCursor(240.0, 0.0, 400.0);
    // 起表第一帧之前不应该已经瞬移到目标：这是弹簧与「直接赋值」的区别
    QVERIFY2(animator.cursor() < 240.0, "cursor must not jump to the target immediately");
    QVERIFY(MagnifyAnimatorTestApi::ticking(animator));

    QTRY_VERIFY_WITH_TIMEOUT(qAbs(animator.cursor() - 240.0) < 1.0, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!MagnifyAnimatorTestApi::ticking(animator), 3000);
    QCOMPARE(animator.cursor(), 240.0);
}

void MagnifyAnimatorTest::snapTo_alignsImmediately()
{
    MagnifyAnimator animator;
    // 两个 setter 都只改目标值：定时器必须已经在跑，但值还没动
    animator.setAmount(1.0);
    animator.setCursor(300.0, 0.0, 400.0);
    QVERIFY2(MagnifyAnimatorTestApi::ticking(animator),
             "setAmount / setCursor must start the timer");
    QCOMPARE(animator.cursor(), 0.0);
    QCOMPARE(animator.amount(), 0.0);

    animator.snapTo(123.0, 0.75);
    QCOMPARE(animator.cursor(), 123.0);
    QCOMPARE(animator.amount(), 0.75);
    QVERIFY2(!MagnifyAnimatorTestApi::ticking(animator), "snapTo must stop the timer");
}

void MagnifyAnimatorTest::setActiveFalse_freezesValue()
{
    MagnifyAnimator animator;
    animator.snapTo(0.0, 0.0);
    animator.setAmount(1.0);

    // 先让它动起来再冻结：停在 30% 左右时还有一大段路要走
    QTRY_VERIFY_WITH_TIMEOUT(animator.amount() > 0.3, 3000);
    animator.setActive(false);
    QVERIFY(!MagnifyAnimatorTestApi::ticking(animator));

    const qreal frozen = animator.amount();
    QVERIFY2(frozen > 0.0 && frozen < 1.0, "freeze point must be mid-animation");
    QTest::qWait(80);
    QCOMPARE(animator.amount(), frozen);

    // 重新启用后继续朝目标收敛
    animator.setActive(true);
    QVERIFY2(MagnifyAnimatorTestApi::ticking(animator), "setActive(true) must resume the timer");
    QTRY_VERIFY_WITH_TIMEOUT(animator.amount() > 0.99, 3000);
}

void MagnifyAnimatorTest::fixedSteps_convergeAndThenStop()
{
    MagnifyAnimator animator;
    // 先停用定时器：之后只能靠 advanceForTesting 推进，结果完全确定
    animator.setActive(false);
    animator.snapTo(0.0, 0.0);

    QSignalSpy spy(&animator, &MagnifyAnimator::updated);
    animator.setCursor(200.0, 0.0, 400.0);
    QVERIFY2(!MagnifyAnimatorTestApi::ticking(animator),
             "inactive animator must not tick by itself");

    // 推进 1 秒（240 步 × 1/240 秒）：远超弹簧的收敛时间
    for (qsizetype step = 0; step < 240; ++step)
    {
        MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    }
    QVERIFY2(qAbs(animator.cursor() - 200.0) <= 0.5, "cursor must converge to the target");
    QVERIFY2(spy.count() > 0, "each advancing step must emit updated()");
    QCOMPARE(animator.cursor(), 200.0);

    // 已经收敛：再推进不产生新值，也不再发信号
    const qsizetype emitted = spy.count();
    MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    QCOMPARE(spy.count(), emitted);
    QCOMPARE(animator.cursor(), 200.0);
}

void MagnifyAnimatorTest::setAmount_clampsToUnitRange()
{
    MagnifyAnimator animator;
    animator.setActive(false);
    animator.snapTo(0.0, 0.0);

    animator.setAmount(5.0);
    for (qsizetype step = 0; step < 240; ++step)
    {
        MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    }
    QCOMPARE(animator.amount(), 1.0);

    animator.setAmount(-5.0);
    for (qsizetype step = 0; step < 480; ++step)
    {
        MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    }
    QCOMPARE(animator.amount(), 0.0);

    // NaN 按 0 处理，不会把非法值灌进弹簧
    animator.setAmount(std::nan(""));
    for (qsizetype step = 0; step < 240; ++step)
    {
        MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    }
    QCOMPARE(animator.amount(), 0.0);
}

void MagnifyAnimatorTest::setCursor_clampsToHostRange()
{
    MagnifyAnimator animator;
    animator.setActive(false);
    animator.snapTo(100.0, 1.0);

    // 超过上端：夹到 300
    animator.setCursor(900.0, 0.0, 300.0);
    for (qsizetype step = 0; step < 240; ++step)
    {
        MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    }
    QCOMPARE(animator.cursor(), 300.0);

    // 低于下端：夹到 0
    animator.setCursor(-50.0, 0.0, 300.0);
    for (qsizetype step = 0; step < 240; ++step)
    {
        MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    }
    QCOMPARE(animator.cursor(), 0.0);
}

void MagnifyAnimatorTest::smallJitter_snapsWithoutTicking()
{
    MagnifyAnimator animator;
    animator.snapTo(100.0, 0.0);

    // 弹簧已静止，目标只差 0.005px：直接吸附，不起表也不留抖动
    animator.setCursor(100.005, 0.0, 400.0);
    QCOMPARE(animator.cursor(), 100.005);
    QVERIFY2(!MagnifyAnimatorTestApi::ticking(animator),
             "sub-pixel jitter must not start the timer");

    // 差值超过阈值时还是要走弹簧
    animator.setCursor(160.0, 0.0, 400.0);
    QVERIFY2(MagnifyAnimatorTestApi::ticking(animator), "a real move must start the timer");
}

void MagnifyAnimatorTest::settleVelocity_usesFrameSeconds()
{
    MagnifyAnimator animator;

    // 位置容差 0.05px、换算帧长 1/60s → 速度容差必须是 3 px/s。
    // 写成「位置容差 × 一帧秒数」会得到 0.00083，判据紧 3600 倍，弹簧尾巴要多跑几百毫秒
    constexpr qreal kCursorEpsilon = 0.05;
    constexpr qreal kFrameSeconds = 1.0 / 60.0;
    const qreal velocity = MagnifyAnimatorTestApi::cursorSettleVelocity(animator);
    QVERIFY2(qAbs(velocity - kCursorEpsilon / kFrameSeconds) <= 1e-9,
             "velocity tolerance must be positionEpsilon / frameSeconds");
    QVERIFY2(velocity > kCursorEpsilon,
             "velocity tolerance must be looser than the position tolerance");

    // 刚 snap 过的状态算已收敛；一帧都还没推进的初始状态也是收敛
    animator.snapTo(200.0, 1.0);
    QVERIFY(MagnifyAnimatorTestApi::settled(animator));
}

void MagnifyAnimatorTest::cursorSettlesWithinBoundedFrames()
{
    MagnifyAnimator animator;
    animator.setActive(false);
    animator.snapTo(0.0, 0.0);
    animator.setCursor(200.0, 0.0, 400.0);

    // 200px 的位移在 ζ=0.9 / 刚度 260 下约 0.6s（≈150 帧）收敛；
    // 速度容差方向写反时会拖到 1.1s（≈260 帧），因此 200 帧是能区分两种实现的界
    constexpr qsizetype kFrameLimit = 200;
    qsizetype frames = 0;
    while (!MagnifyAnimatorTestApi::settled(animator) && frames < kFrameLimit)
    {
        MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
        ++frames;
    }

    QVERIFY2(MagnifyAnimatorTestApi::settled(animator),
             "cursor spring must settle within 200 frames");
    QVERIFY2(frames >= 20, "a 200px move must not settle instantly");
    QCOMPARE(animator.cursor(), 200.0);
}

void MagnifyAnimatorTest::zeroDamping_settlesAndStopsEmitting()
{
    MagnifyAnimator animator;
    my_dock::dock::SpringConfig config;
    config.damping = 0.0;  // 无阻尼振荡：不特殊处理就永远等不到 settled
    MagnifyAnimatorTestApi::setSpringConfig(animator, config);

    // 接管定时器，按固定帧推进
    animator.setActive(false);
    animator.snapTo(0.0, 0.0);

    QSignalSpy spy(&animator, &MagnifyAnimator::updated);
    animator.setCursor(200.0, 0.0, 400.0);
    animator.setAmount(1.0);

    // 无阻尼按「直接吸附」处理：一帧之内对齐
    MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    QCOMPARE(animator.cursor(), 200.0);
    QCOMPARE(animator.amount(), 1.0);
    QVERIFY(MagnifyAnimatorTestApi::settled(animator));

    // 之后不再推进、不再发信号：动画器不会带着 5ms 定时器常驻
    const qsizetype emitted = spy.count();
    for (qsizetype step = 0; step < 120; ++step)
    {
        MagnifyAnimatorTestApi::advance(animator, 1.0 / 240.0);
    }
    QCOMPARE(spy.count(), emitted);
    QCOMPARE(animator.cursor(), 200.0);
    QCOMPARE(animator.amount(), 1.0);
}

void MagnifyAnimatorTest::updated_emittedWhileAnimating()
{
    MagnifyAnimator animator;
    QSignalSpy spy(&animator, &MagnifyAnimator::updated);

    animator.setAmount(1.0);
    // 5ms 定时器 + 至少几百毫秒的动画：等它自己累计到若干帧（不能只看第一帧就断言）
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 5, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!MagnifyAnimatorTestApi::ticking(animator), 3000);
    QVERIFY(animator.amount() > 0.99);
}

QTEST_MAIN(MagnifyAnimatorTest)

#include "tst_magnifyanimator.moc"
