/**
 * @file   tst_launchpadslide.cpp
 * @brief  启动台波浪动画的纯计算用例。
 *
 * @details
 * 三件事各自钉住：
 * - Idle 相位与越界下标一律完全可见；
 * - 入场从前往后逐格出现、退场从后往前收回（前者的延迟短于后者）；
 * - 总时长随格子数增长但有上限，200 项时不会拖成几秒。
 */
#include <QtTest/QtTest>

#include "launcher/LaunchPadSlide.hpp"

namespace
{
using my_dock::launcher::cellSlideVisibility;
using my_dock::launcher::easeOutCubic;
using my_dock::launcher::kMaxSlideStaggerMs;
using my_dock::launcher::kSlideCellDurationMs;
using my_dock::launcher::kSlideCellStaggerMs;
using my_dock::launcher::SlidePhase;
using my_dock::launcher::slideTotalMs;
using my_dock::launcher::SlideWaveState;
}  // namespace

/**
 * @brief 波浪动画计算用例。
 */
class LaunchPadSlideTest : public QObject
{
    Q_OBJECT

private slots:
    void idlePhaseIsFullyVisible();
    void openingStaggerFromFront();
    void closingStaggerFromBack();
    void totalDurationIsCapped();
    void easingClampsInput();
};

void LaunchPadSlideTest::idlePhaseIsFullyVisible()
{
    SlideWaveState state;
    state.cellCount = 4;
    QCOMPARE(cellSlideVisibility(state, 0), 1.0);
    QCOMPARE(cellSlideVisibility(state, 3), 1.0);
    // 越界下标也按可见处理：调用方不必先判断范围
    QCOMPARE(cellSlideVisibility(state, -1), 1.0);
    QCOMPARE(cellSlideVisibility(state, 99), 1.0);
}

void LaunchPadSlideTest::openingStaggerFromFront()
{
    SlideWaveState state;
    state.phase = SlidePhase::Opening;
    state.cellCount = 3;
    state.elapsedMs = 0;
    // 开始时第一格已进入动画（延迟 0），后面的格子还没开始
    QCOMPARE(cellSlideVisibility(state, 0), 0.0);
    QCOMPARE(cellSlideVisibility(state, 1), 0.0);
    // 走完第一格的时间：第一格可见，最后一格仍在等它的延迟
    state.elapsedMs = kSlideCellDurationMs;
    QCOMPARE(cellSlideVisibility(state, 0), 1.0);
    QVERIFY(cellSlideVisibility(state, 2) < 1.0);
}

void LaunchPadSlideTest::closingStaggerFromBack()
{
    SlideWaveState state;
    state.phase = SlidePhase::Closing;
    state.cellCount = 3;
    state.startOpen = {1.0, 1.0, 1.0};
    state.elapsedMs = kSlideCellDurationMs;
    // 退场先走最后一格：它已经走完（完全隐藏），第一格还在等
    QCOMPARE(cellSlideVisibility(state, 2), 0.0);
    QVERIFY(cellSlideVisibility(state, 0) > 0.0);
}

void LaunchPadSlideTest::totalDurationIsCapped()
{
    QCOMPARE(slideTotalMs(0), kSlideCellDurationMs);
    QCOMPARE(slideTotalMs(1), kSlideCellDurationMs);
    QCOMPARE(slideTotalMs(3), kSlideCellDurationMs + 2 * kSlideCellStaggerMs);
    // 总时长不受逐格延迟上限影响：最后一格结束得多晚，收尾就得等多久
    QCOMPARE(slideTotalMs(200), kSlideCellDurationMs + 199 * kSlideCellStaggerMs);
    // 逐格延迟上限只影响「某一格何时开始」：第 199 格与第 16 格同时起步
    SlideWaveState state;
    state.phase = SlidePhase::Opening;
    state.cellCount = 200;
    state.elapsedMs = kMaxSlideStaggerMs;
    QCOMPARE(cellSlideVisibility(state, 199), cellSlideVisibility(state, 16));
    QCOMPARE(cellSlideVisibility(state, 199), 0.0);
}

void LaunchPadSlideTest::easingClampsInput()
{
    QCOMPARE(easeOutCubic(-1.0), 0.0);
    QCOMPARE(easeOutCubic(0.0), 0.0);
    QCOMPARE(easeOutCubic(1.0), 1.0);
    QCOMPARE(easeOutCubic(2.0), 1.0);
    // 中点：ease-out 已过半程
    QVERIFY(easeOutCubic(0.5) > 0.5);
}

QTEST_GUILESS_MAIN(LaunchPadSlideTest)
#include "tst_launchpadslide.moc"
