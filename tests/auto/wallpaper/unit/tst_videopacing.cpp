/**
 * @file   tst_videopacing.cpp
 * @brief  VideoPacing 单元测试：单拍上限、落后对齐，以及「回读变慢」退化场景的回归。
 *
 * @details
 * 现场问题是：60fps 素材、30fps 输出时，每拍要跨两帧；如果每跨一帧都做一次 4K 回读
 * （11~22 ms），一拍就会超预算，然后「越追越慢」锁死在每拍解满 8 帧、发布 5/s。
 * 这里用纯逻辑复现同一套节拍：断言
 * - 位置推进严格按每帧时长累加，不会因为单拍上限丢时间；
 * - 单拍推进次数不超过 `kMaxAdvanceFramesPerTick`；
 * - 落后超过 `kMaxVideoLagMs` 时判定为「对齐」而不是继续逐帧追；
 * - 对齐后位置等于墙钟，不再有一拍跨多帧的雪崩。
 */
#include <QTest>
#include <QtGlobal>

#include "wallpaper/media/VideoPacing.hpp"

using my_dock::wallpaper::media::kMaxAdvanceFramesPerTick;
using my_dock::wallpaper::media::kMaxVideoLagMs;
using my_dock::wallpaper::media::VideoPacing;

namespace
{
/// 60fps 素材的帧时长（毫秒）。
constexpr qint64 kFrameDuration60 = 17;

/// 30fps 输出的拍间隔（毫秒）。
constexpr qint64 kTickMs = 33;
}  // namespace

/**
 * @brief 视频节奏用例。
 */
class TestVideoPacing : public QObject
{
    Q_OBJECT

private slots:
    void freshState_startsAtZero();
    void shouldAdvance_stopsAtTarget();
    void shouldAdvance_respectsTickCap();
    void onAdvanced_accumulatesDurations();
    void onAdvanced_treatsNonPositiveAsOne();
    void shouldResync_onlyPastLagLimit();
    void resyncTo_jumpsToTarget();
    void sixtyFpsOnThirtyTick_advancesAboutTwoFramesPerTick();
    void regression_slowReadback_doesNotSpiral();
};

void TestVideoPacing::freshState_startsAtZero()
{
    VideoPacing pacing;
    QCOMPARE(pacing.positionMs(), qint64{0});
    QVERIFY(pacing.shouldAdvance(0, 0));
}

void TestVideoPacing::shouldAdvance_stopsAtTarget()
{
    VideoPacing pacing;
    pacing.onAdvanced(17);
    // 位置 17 > 目标 10：本拍不用再推进
    QVERIFY(!pacing.shouldAdvance(10, 1));
    // 位置 17 <= 目标 17：还要推进一帧才能覆盖到 17
    QVERIFY(pacing.shouldAdvance(17, 1));
}

void TestVideoPacing::shouldAdvance_respectsTickCap()
{
    VideoPacing pacing;
    QVERIFY(pacing.shouldAdvance(10000, kMaxAdvanceFramesPerTick - 1));
    QVERIFY(!pacing.shouldAdvance(10000, kMaxAdvanceFramesPerTick));
}

void TestVideoPacing::onAdvanced_accumulatesDurations()
{
    VideoPacing pacing;
    pacing.onAdvanced(16);
    pacing.onAdvanced(17);
    pacing.onAdvanced(16);
    QCOMPARE(pacing.positionMs(), qint64{49});
}

void TestVideoPacing::onAdvanced_treatsNonPositiveAsOne()
{
    VideoPacing pacing;
    pacing.onAdvanced(0);
    pacing.onAdvanced(-5);
    QCOMPARE(pacing.positionMs(), qint64{2});
}

void TestVideoPacing::shouldResync_onlyPastLagLimit()
{
    VideoPacing pacing;
    pacing.onAdvanced(kMaxVideoLagMs);
    // 位置 = 容差：不算落后
    QVERIFY(!pacing.shouldResync(kMaxVideoLagMs));
    // 目标再往前一点：位置 + 容差 < 目标 成立
    QVERIFY(pacing.shouldResync(kMaxVideoLagMs * 2 + 1));
    QVERIFY(!pacing.shouldResync(kMaxVideoLagMs * 2));
}

void TestVideoPacing::resyncTo_jumpsToTarget()
{
    VideoPacing pacing;
    pacing.resyncTo(1234);
    QCOMPARE(pacing.positionMs(), qint64{1234});
    QVERIFY(!pacing.shouldResync(1234));
}

void TestVideoPacing::sixtyFpsOnThirtyTick_advancesAboutTwoFramesPerTick()
{
    VideoPacing pacing;
    qint64 target = 0;
    qint32 advancedTotal = 0;
    for (qint32 tick = 0; tick < 30; ++tick)
    {
        target += kTickMs;
        qint32 advanced = 0;
        while (pacing.shouldAdvance(target, advanced))
        {
            pacing.onAdvanced(kFrameDuration60);
            ++advanced;
            ++advancedTotal;
        }
        // 60fps 素材在 33ms 一拍下最多跨 3 帧（17*2=34 刚好跨过 33）
        QVERIFY2(advanced <= 3, qPrintable(QStringLiteral("advanced=%1").arg(advanced)));
    }
    // 30 拍 ≈ 990ms 墙钟，按 17ms 一帧约 58 帧
    QVERIFY2(advancedTotal >= 55 && advancedTotal <= 62,
             qPrintable(QStringLiteral("advancedTotal=%1").arg(advancedTotal)));
}

void TestVideoPacing::regression_slowReadback_doesNotSpiral()
{
    // 现场退化：一拍里如果对每一帧都做回读，回读变慢后位置追不上墙钟，最终每拍解满 8 帧。
    // 新节奏下「被跳过的帧」只累加时长，不做重活：位置每拍仍然能覆盖到墙钟，
    // 因此对齐永远不触发，发布节奏严格等于拍节奏。
    VideoPacing pacing;
    qint64 target = 0;
    qint32 resyncs = 0;
    for (qint32 tick = 0; tick < 60; ++tick)
    {
        target += kTickMs;
        qint32 advanced = 0;
        while (pacing.shouldAdvance(target, advanced))
        {
            pacing.onAdvanced(kFrameDuration60);
            ++advanced;
        }
        if (pacing.shouldResync(target))
        {
            ++resyncs;
            pacing.resyncTo(target);
        }
        // 关键断言：每拍都能追上墙钟，不会累积落后
        QVERIFY(pacing.positionMs() >= target - kFrameDuration60);
    }
    QCOMPARE(resyncs, 0);
}

QTEST_GUILESS_MAIN(TestVideoPacing)

#include "tst_videopacing.moc"
