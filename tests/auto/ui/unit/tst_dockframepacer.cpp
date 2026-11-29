/**
 * @file   tst_dockframepacer.cpp
 * @brief  `DockFramePacer` 的节拍合并与慢帧降档用例。
 *
 * @details
 * 帧节奏是纯时序逻辑，用假回调就能在无 GUI 的用例里驱动：
 * - 档位吸附与间隔下发（`configure()` 注入的 IntervalFn 收到什么）；
 * - 连续慢帧才降档、夹一帧快帧即清零、最低档不再降；
 * - 重绘请求合并：已排定一帧时不重复安排，到期后只画一次。
 */
#include <QtTest/QtTest>

#include "core/DockSettings.hpp"
#include "ui/dock/DockFramePacer.hpp"

namespace
{
using my_dock::ui::DockFramePacer;
namespace core = my_dock::core;

/**
 * @brief 记录回调收到的帧率与间隔，便于断言下发内容。
 */
struct Recorder
{
    qint32 repaints{0};         ///< 重绘次数
    qint32 lastFps{0};          ///< 最近一次下发的帧率
    qint32 lastIntervalMs{0};   ///< 最近一次下发的间隔
    qint32 intervalChanges{0};  ///< 下发次数
};

/// @brief 构造一个带记录器的 pacer。
void configurePacer(DockFramePacer& pacer, Recorder& recorder)
{
    pacer.configure(
        [&recorder]()
        {
            ++recorder.repaints;
        },
        [&recorder](qint32 fps, qint32 intervalMs)
        {
            ++recorder.intervalChanges;
            recorder.lastFps = fps;
            recorder.lastIntervalMs = intervalMs;
        });
}
}  // namespace

/**
 * @brief 帧节奏用例。
 */
class DockFramePacerTest : public QObject
{
    Q_OBJECT

private slots:
    void applyUserFrameRateSnapsAndPublishes();
    void slowFramesDowngradeOneLevel();
    void fastFrameResetsSlowCount();
    void lowestLevelDoesNotDowngrade();
    void requestRepaintCoalesces();
    void firstRequestRepaintsImmediately();
};

void DockFramePacerTest::applyUserFrameRateSnapsAndPublishes()
{
    DockFramePacer pacer;
    Recorder recorder;
    configurePacer(pacer, recorder);

    // 100 不是合法档位：吸附到 90，间隔 1000/90 = 11
    pacer.applyUserFrameRate(100);
    QCOMPARE(pacer.effectiveFps(), 90);
    QCOMPARE(recorder.lastFps, 90);
    QCOMPARE(recorder.lastIntervalMs, 11);
    // 越界值同样收敛到最近的合法档位
    pacer.applyUserFrameRate(1000);
    QCOMPARE(pacer.effectiveFps(), core::kMaxRenderFps);
    pacer.applyUserFrameRate(1);
    QCOMPARE(pacer.effectiveFps(), core::kMinRenderFps);
}

void DockFramePacerTest::slowFramesDowngradeOneLevel()
{
    DockFramePacer pacer;
    Recorder recorder;
    configurePacer(pacer, recorder);
    pacer.applyUserFrameRate(120);
    QCOMPARE(pacer.effectiveFps(), 120);

    // 每帧都超过预算的 80%：连续 20 帧后降一档到 90
    for (qint32 i = 0; i < 19; ++i)
    {
        pacer.notePaintCost(100, true);
    }
    QCOMPARE(pacer.effectiveFps(), 120);
    pacer.notePaintCost(100, true);
    QCOMPARE(pacer.effectiveFps(), 90);
    QCOMPARE(recorder.lastIntervalMs, 11);
}

void DockFramePacerTest::fastFrameResetsSlowCount()
{
    DockFramePacer pacer;
    Recorder recorder;
    configurePacer(pacer, recorder);
    pacer.applyUserFrameRate(120);

    for (qint32 i = 0; i < 19; ++i)
    {
        pacer.notePaintCost(100, true);
    }
    // 夹一帧快帧：慢帧计数清零，再攒 19 帧也不该降档
    pacer.notePaintCost(1, true);
    for (qint32 i = 0; i < 19; ++i)
    {
        pacer.notePaintCost(100, true);
    }
    QCOMPARE(pacer.effectiveFps(), 120);
}

void DockFramePacerTest::lowestLevelDoesNotDowngrade()
{
    DockFramePacer pacer;
    Recorder recorder;
    configurePacer(pacer, recorder);
    pacer.applyUserFrameRate(core::kMinRenderFps);

    for (qint32 i = 0; i < 100; ++i)
    {
        pacer.notePaintCost(1000, true);
    }
    QCOMPARE(pacer.effectiveFps(), core::kMinRenderFps);
}

void DockFramePacerTest::requestRepaintCoalesces()
{
    DockFramePacer pacer;
    Recorder recorder;
    configurePacer(pacer, recorder);
    pacer.applyUserFrameRate(60);

    // 刚画完一帧：随后的请求都被并到同一帧上，只画一次
    pacer.markPainted();
    pacer.requestRepaint();
    pacer.requestRepaint();
    pacer.requestRepaint();
    QCOMPARE(recorder.repaints, 0);
    QTRY_COMPARE_WITH_TIMEOUT(recorder.repaints, 1, 1000);
    // 合并后不会再补画
    QTest::qWait(60);
    QCOMPARE(recorder.repaints, 1);
}

void DockFramePacerTest::firstRequestRepaintsImmediately()
{
    DockFramePacer pacer;
    Recorder recorder;
    configurePacer(pacer, recorder);
    pacer.applyUserFrameRate(60);

    // 还没画过任何一帧时按「已到期」处理
    pacer.requestRepaint();
    QCOMPARE(recorder.repaints, 1);
}

QTEST_GUILESS_MAIN(DockFramePacerTest)
#include "tst_dockframepacer.moc"
