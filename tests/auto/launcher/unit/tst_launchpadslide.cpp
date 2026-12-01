/**
 * @file   tst_launchpadslide.cpp
 * @brief  启动台逐列波浪动画的纯计算用例。
 *
 * @details
 * 五件事各自钉住：
 * - Idle 相位与越界下标一律完全可见；
 * - 入场按列从左往右、同一列的格子同时起步（不随条目下标变化）；
 * - 退场反向：最右的已用列先走，一列一列收回去；
 * - 波浪只覆盖实际用到的列区间，两端都没有空等（首列从那一段算，退场从最右的已用列算）；
 * - 总时长 = 单列时长 + 最后完成那一列的延迟，列数多时延迟按预算摊开而不是封顶。
 */
#include <QtTest/QtTest>

#include "launcher/LaunchPadSlide.hpp"

namespace
{
using my_dock::launcher::cellSlideVisibility;
using my_dock::launcher::easeOutCubic;
using my_dock::launcher::kMaxSlideStaggerMs;
using my_dock::launcher::kSlideCellDurationMs;
using my_dock::launcher::kSlideColumnStaggerMs;
using my_dock::launcher::slideColumnDelayMs;
using my_dock::launcher::SlidePhase;
using my_dock::launcher::slideTotalMs;
using my_dock::launcher::SlideWaveState;
}  // namespace

/**
 * @brief 逐列波浪动画计算用例。
 */
class LaunchPadSlideTest : public QObject
{
    Q_OBJECT

private slots:
    void idlePhaseIsFullyVisible();
    void openingStaggersColumnsNotCells();
    void closingStaggersFromRightmostColumn();
    void waveSpansUsedColumnsOnly();
    void delayShrinksWithColumnCount();
    void totalDurationFollowsSpan();
    void totalMatchesLastCellArrival();
    void easingClampsInput();
};

void LaunchPadSlideTest::idlePhaseIsFullyVisible()
{
    SlideWaveState state;
    state.cellCount = 4;
    QCOMPARE(cellSlideVisibility(state, 0, 0), 1.0);
    QCOMPARE(cellSlideVisibility(state, 3, 3), 1.0);
    // 越界下标也按可见处理：调用方不必先判断范围
    QCOMPARE(cellSlideVisibility(state, -1, 0), 1.0);
    QCOMPARE(cellSlideVisibility(state, 99, 0), 1.0);
}

void LaunchPadSlideTest::openingStaggersColumnsNotCells()
{
    SlideWaveState state;
    state.phase = SlidePhase::Opening;
    state.columns = 3;
    state.cellCount = 9;
    state.elapsedMs = 0;
    // 开始时第 0 列已进入动画（延迟 0），右边的列还没开始
    QCOMPARE(cellSlideVisibility(state, 0, 0), 0.0);
    QCOMPARE(cellSlideVisibility(state, 1, 1), 0.0);

    // 走完第 0 列的时间：第 0 列全部可见，第 1 列（延迟 1×25）刚起步
    state.elapsedMs = kSlideCellDurationMs;
    QCOMPARE(cellSlideVisibility(state, 0, 0), 1.0);
    QCOMPARE(cellSlideVisibility(state, 3, 0), 1.0);  // 同一列的第 2 行：同样已到位
    QVERIFY(cellSlideVisibility(state, 1, 1) > 0.0);
    QVERIFY(cellSlideVisibility(state, 1, 1) < 1.0);

    // 半程时刻，同一列的格子可见度必须完全一致：波浪单位是「列」而不是条目下标
    state.elapsedMs = kSlideCellDurationMs / 2;
    QCOMPARE(cellSlideVisibility(state, 0, 0), cellSlideVisibility(state, 3, 0));
    QCOMPARE(cellSlideVisibility(state, 1, 1), cellSlideVisibility(state, 4, 1));
    QVERIFY(cellSlideVisibility(state, 4, 1) < cellSlideVisibility(state, 0, 0));
}

void LaunchPadSlideTest::closingStaggersFromRightmostColumn()
{
    SlideWaveState state;
    state.phase = SlidePhase::Closing;
    state.columns = 3;
    state.cellCount = 9;
    state.startOpen = QList<qreal>(9, 1.0);
    state.elapsedMs = 100;
    // 退场先走最右一列：同一时刻它比左边两列更接近隐藏，最左一列还在等
    QVERIFY(cellSlideVisibility(state, 2, 2) < cellSlideVisibility(state, 1, 1));
    QVERIFY(cellSlideVisibility(state, 1, 1) < cellSlideVisibility(state, 0, 0));
    // 同一列的所有格子完全同步（第 2 行的第 3 列与第 1 行的第 3 列一致）
    QCOMPARE(cellSlideVisibility(state, 2, 2), cellSlideVisibility(state, 5, 2));

    // 走完最右一列的时间：它已经收回（完全隐藏）
    state.elapsedMs = kSlideCellDurationMs;
    QCOMPARE(cellSlideVisibility(state, 2, 2), 0.0);
    QCOMPARE(cellSlideVisibility(state, 5, 2), 0.0);
    QVERIFY(cellSlideVisibility(state, 0, 0) > 0.0);
}

void LaunchPadSlideTest::waveSpansUsedColumnsOnly()
{
    // 过滤后只剩第 5–7 列有图标：退场从第 7 列（最右的已用列）立刻起步，
    // 不会先空等右边那些没图标的列（它们不属于这段波浪）
    SlideWaveState state;
    state.phase = SlidePhase::Closing;
    state.columns = 3;
    state.firstColumn = 5;
    state.cellCount = 3;
    state.startOpen = QList<qreal>(3, 1.0);
    state.elapsedMs = 1;
    QVERIFY(cellSlideVisibility(state, 2, 7) < 1.0);  // 最右的已用列：延迟 0，已在移出
    QCOMPARE(cellSlideVisibility(state, 0, 5), 1.0);  // 最左的已用列：还在等它的延迟

    // 区间外的格子（例如窗口被 resize 后跑到更右边）按端点处理，不会算到预算之外
    QCOMPARE(cellSlideVisibility(state, 2, 99), cellSlideVisibility(state, 2, 7));

    // 总时长按跨度 3 列算：到点时最左的已用列恰好收回
    state.elapsedMs = slideTotalMs(state.columns);
    QCOMPARE(cellSlideVisibility(state, 0, 5), 0.0);
    QCOMPARE(cellSlideVisibility(state, 1, 6), 0.0);
}

void LaunchPadSlideTest::delayShrinksWithColumnCount()
{
    // 列数不多时按固定步长：第 3 列延迟 2×25
    QCOMPARE(slideColumnDelayMs(0, 4), qint64{0});
    QCOMPARE(slideColumnDelayMs(2, 4), 2 * kSlideColumnStaggerMs);

    // 列数很多时按预算摊开（不是把延迟封顶）：最后一列恰好用满预算，
    // 且越靠后的列依然越晚起步（不会出现后半个屏幕同时弹出）
    const qint32 wideColumns = 200;
    QVERIFY(slideColumnDelayMs(1, wideColumns) < kSlideColumnStaggerMs);
    QCOMPARE(slideColumnDelayMs(wideColumns - 1, wideColumns), kMaxSlideStaggerMs);
    QVERIFY(slideColumnDelayMs(100, wideColumns) < slideColumnDelayMs(150, wideColumns));

    // 位置越界（列数变少、条目被删）先夹到合法范围，不会算出超过预算的延迟
    QCOMPARE(slideColumnDelayMs(999, 3), slideColumnDelayMs(2, 3));
    QCOMPARE(slideColumnDelayMs(-5, 3), qint64{0});
    // 只有一列时没有「列间隔」，延迟恒为 0
    QCOMPARE(slideColumnDelayMs(0, 1), qint64{0});
    QCOMPARE(slideColumnDelayMs(5, 1), qint64{0});
}

void LaunchPadSlideTest::totalDurationFollowsSpan()
{
    QCOMPARE(slideTotalMs(1), kSlideCellDurationMs);
    QCOMPARE(slideTotalMs(3), kSlideCellDurationMs + 2 * kSlideColumnStaggerMs);
    // 跨度再大也封在「单列时长 + 延迟预算」以内
    QCOMPARE(slideTotalMs(20), kSlideCellDurationMs + kMaxSlideStaggerMs);
    QCOMPARE(slideTotalMs(200), kSlideCellDurationMs + kMaxSlideStaggerMs);
    // 越界的跨度（0 / 负数）按一列处理
    QCOMPARE(slideTotalMs(0), kSlideCellDurationMs);
}

void LaunchPadSlideTest::totalMatchesLastCellArrival()
{
    // 总时长必须恰好是「最后一格就位」的时刻：到点时全部到位，差 1ms 时最后一格仍未到位
    // （否则窗口会在全部消失之后空等，期间输入被屏蔽）
    const struct
    {
        SlidePhase phase;
        qint32 columns;      ///< 波浪跨度
        qint32 firstColumn;  ///< 波浪覆盖的首列（绝对列号）
    } cases[] = {{SlidePhase::Opening, 3, 0},
                 {SlidePhase::Opening, 40, 7},
                 {SlidePhase::Closing, 3, 0},
                 {SlidePhase::Closing, 40, 5}};

    for (const auto& item : cases)
    {
        // 最后完成的格子：入场是最右的已用列，退场反序后是最左的已用列
        const qint32 lastColumn = item.phase == SlidePhase::Opening
                                      ? item.firstColumn + item.columns - 1
                                      : item.firstColumn;
        SlideWaveState state;
        state.phase = item.phase;
        state.columns = item.columns;
        state.firstColumn = item.firstColumn;
        state.cellCount = item.columns;
        state.startOpen = QList<qreal>(item.columns, 1.0);

        const qint64 total = slideTotalMs(item.columns);
        const qreal target = item.phase == SlidePhase::Opening ? 1.0 : 0.0;

        state.elapsedMs = total - 1;
        QVERIFY2(cellSlideVisibility(state, 0, lastColumn) != target,
                 "最后一列在总时长之前就到位了，退场会白等");
        state.elapsedMs = total;
        QCOMPARE(cellSlideVisibility(state, 0, lastColumn), target);
    }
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
