/**
 * @file   tst_publishpacer.cpp
 * @brief  PublishPacer 单元测试：精确间隔、刷新周期整数倍、误差不累积与落后对齐。
 *
 * @details
 * 现场实测：按毫秒整数排拍（`1000/30 = 33`）时发布间隔落在 32.4ms，而 120Hz 屏幕上 30fps
 * 应当是每 4 个刷新周期一帧（33.333ms）—— 每帧都在 vsync 网格上漂移，画面就会周期性地
 * 出现一次短帧。本用例锁住三条性质：
 * - 间隔用微秒、且优先取「刷新周期的整数倍」；
 * - 正常节奏下每拍等待「截止时刻 − 现在」，误差不累积；
 * - 单拍耗时会被下一拍的等待吸收；越过截止时刻则重新对齐，不连发补拍。
 */
#include <QTest>
#include <QtGlobal>

#include "wallpaperhost/PublishPacer.hpp"

using my_dock::wallpaperhost::PublishPacer;

namespace
{
/// 30fps 的精确间隔（微秒）：1000/30 秒。
constexpr qint64 kIntervalUs30 = 33333;
}  // namespace

/**
 * @brief 发帧节拍用例。
 */
class TestPublishPacer : public QObject
{
    Q_OBJECT

private slots:
    void interval_usesFrameRate();
    void interval_prefersRefreshPeriods();
    void steadyCadence_doesNotAccumulateDrift();
    void workTime_isAbsorbedByNextWait();
    void behindMoreThanOneInterval_realigns();
    void tickOverranOneInterval_realignsInsteadOfBursting();
    void wait_isNeverZero();
    void setMaxFps_clampsAndUpdatesInterval();
};

void TestPublishPacer::interval_usesFrameRate()
{
    // 刷新率未知时按 1000/maxFps 排（微秒精度）
    QCOMPARE(PublishPacer(30).intervalUs(), kIntervalUs30);
    QCOMPARE(PublishPacer(60).intervalUs(), qint64{16667});
    QCOMPARE(PublishPacer(24).intervalUs(), qint64{41667});
}

void TestPublishPacer::interval_prefersRefreshPeriods()
{
    // 120Hz 上 30fps = 每 4 个刷新周期一帧（33.333ms），不是 33ms
    PublishPacer pacer(30);
    pacer.setDisplayRefreshHz(120.0);
    QCOMPARE(pacer.intervalUs(), kIntervalUs30);
    QCOMPARE(pacer.displayRefreshHz(), 120.0);
    // 60Hz 上 30fps = 2 个周期，仍是 33.333ms
    pacer.setDisplayRefreshHz(60.0);
    QCOMPARE(pacer.intervalUs(), kIntervalUs30);
    // 刷新率与帧率不成整数比（144/30 = 4.8）时退回 1000/fps
    pacer.setDisplayRefreshHz(144.0);
    QCOMPARE(pacer.intervalUs(), kIntervalUs30);
    // 无效刷新率按未知处理
    pacer.setDisplayRefreshHz(0.0);
    QCOMPARE(pacer.intervalUs(), kIntervalUs30);
    QCOMPARE(pacer.displayRefreshHz(), 0.0);
}

void TestPublishPacer::steadyCadence_doesNotAccumulateDrift()
{
    PublishPacer pacer(30);
    pacer.align(0);
    // 对齐后第一个截止时刻是一个间隔之后
    QCOMPARE(pacer.deadlineUs(), kIntervalUs30);
    // 每次都在截止时刻醒来：截止时刻严格按间隔推进，等待恒为间隔
    qint64 lastDeadline = pacer.deadlineUs();
    for (qint32 tick = 0; tick < 30; ++tick)
    {
        const qint64 wait = pacer.waitAfter(pacer.deadlineUs());
        QCOMPARE(wait, kIntervalUs30);
        QCOMPARE(pacer.deadlineUs() - lastDeadline, kIntervalUs30);
        lastDeadline = pacer.deadlineUs();
    }
    // 30 拍后截止时刻正好是 31 个间隔（没有累积误差）
    QCOMPARE(lastDeadline, 31 * kIntervalUs30);
}

void TestPublishPacer::workTime_isAbsorbedByNextWait()
{
    PublishPacer pacer(30);
    const qint64 start = 2000000;
    pacer.align(start);
    // 第一拍在 start+33333 触发，处理花了 20000µs
    const qint64 now = start + kIntervalUs30 + 20000;
    const qint64 wait = pacer.waitAfter(now);
    // 下一拍仍然落在 start+66666，所以只需再等 13333µs
    QCOMPARE(wait, qint64{13333});
    QCOMPARE(pacer.deadlineUs(), start + 2 * kIntervalUs30);
}

void TestPublishPacer::behindMoreThanOneInterval_realigns()
{
    PublishPacer pacer(30);
    const qint64 start = 3000000;
    pacer.align(start);
    // 机器卡了 200ms 才完成这一拍：不应该连发好几拍去补，直接按整间隔重新起算
    const qint64 now = start + 200000;
    const qint64 wait = pacer.waitAfter(now);
    QCOMPARE(wait, kIntervalUs30);
    QCOMPARE(pacer.deadlineUs(), now + kIntervalUs30);
}

void TestPublishPacer::tickOverranOneInterval_realignsInsteadOfBursting()
{
    PublishPacer pacer(30);
    const qint64 start = 4000000;
    pacer.align(start);
    // 这一拍在 start+33333 触发，但处理花了 60000µs（> 一个间隔）：下一拍已经错过
    const qint64 now = start + kIntervalUs30 + 60000;
    const qint64 wait = pacer.waitAfter(now);
    // 不能返回 1µs 连发补拍：重新对齐，等一个完整间隔
    QCOMPARE(wait, kIntervalUs30);
    QCOMPARE(pacer.deadlineUs(), now + kIntervalUs30);
}

void TestPublishPacer::wait_isNeverZero()
{
    PublishPacer pacer(30);
    pacer.align(0);
    // 恰好在截止时刻完成：仍要等一个正数微秒，避免同一个事件循环里连发两次
    const qint64 wait = pacer.waitAfter(pacer.deadlineUs());
    QVERIFY(wait >= 1);
}

void TestPublishPacer::setMaxFps_clampsAndUpdatesInterval()
{
    PublishPacer pacer(30);
    pacer.setMaxFps(60);
    QCOMPARE(pacer.maxFps(), qint32{60});
    QCOMPARE(pacer.intervalUs(), qint64{16667});
    // 非法值夹到 1，间隔仍是正数
    pacer.setMaxFps(0);
    QCOMPARE(pacer.maxFps(), qint32{1});
    QVERIFY(pacer.intervalUs() >= 1);
}

QTEST_GUILESS_MAIN(TestPublishPacer)

#include "tst_publishpacer.moc"
