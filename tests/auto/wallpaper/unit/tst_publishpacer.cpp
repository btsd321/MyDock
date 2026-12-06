/**
 * @file   tst_publishpacer.cpp
 * @brief  PublishPacer 单元测试：绝对截止时刻、误差不累积、落后对齐与帧率夹取。
 *
 * @details
 * 现场实测：`QTimer` 重复触发的发布间隔在 32~61ms 之间抖动（长尾 40~61ms，夹着 25~31ms
 * 的补偿）。节拍器把「下一拍」改成绝对时刻，本用例锁住三条性质：
 * - 正常节奏下每拍等待「截止时刻 − 现在」，误差不累积；
 * - 单拍耗时（比如 20ms）会被下一拍的等待吸收，不会把间隔撑成 33+20ms；
 * - 落后超过一整拍时重新对齐，不连发补拍。
 */
#include <QTest>
#include <QtGlobal>

#include "wallpaperhost/PublishPacer.hpp"

using my_dock::wallpaperhost::PublishPacer;

/**
 * @brief 发帧节拍用例。
 */
class TestPublishPacer : public QObject
{
    Q_OBJECT

private slots:
    void interval_usesFrameRate();
    void steadyCadence_doesNotAccumulateDrift();
    void workTime_isAbsorbedByNextWait();
    void behindMoreThanOneInterval_realigns();
    void tickOverranOneInterval_realignsInsteadOfBursting();
    void wait_isNeverZero();
    void setMaxFps_clampsAndUpdatesInterval();
};

void TestPublishPacer::interval_usesFrameRate()
{
    QCOMPARE(PublishPacer(30).intervalMs(), qint32{33});
    QCOMPARE(PublishPacer(60).intervalMs(), qint32{16});
    QCOMPARE(PublishPacer(24).intervalMs(), qint32{41});
}

void TestPublishPacer::steadyCadence_doesNotAccumulateDrift()
{
    PublishPacer pacer(30);
    const qint64 start = 1000;
    pacer.align(start);
    // 对齐后第一个截止时刻是一个间隔之后
    QCOMPARE(pacer.deadlineMs(), start + pacer.intervalMs());
    // 每次都在截止时刻醒来：截止时刻严格按 33ms 推进，等待恒为 33ms
    qint64 lastDeadline = pacer.deadlineMs();
    qint64 now = lastDeadline;
    for (qint32 tick = 0; tick < 30; ++tick)
    {
        const qint32 wait = pacer.waitAfter(now);
        QCOMPARE(wait, qint32{33});
        now += wait;
        QCOMPARE(pacer.deadlineMs() - lastDeadline, qint64{33});
        lastDeadline = pacer.deadlineMs();
    }
    // 30 拍后截止时刻仍在起点 + 31×33ms（没有累积误差）
    QCOMPARE(lastDeadline, start + 31 * 33);
}

void TestPublishPacer::workTime_isAbsorbedByNextWait()
{
    PublishPacer pacer(30);
    const qint64 start = 2000;
    pacer.align(start);
    // 第一拍在 start+33 触发，处理花了 20ms
    const qint64 now = start + 33 + 20;
    const qint32 wait = pacer.waitAfter(now);
    // 下一拍仍然落在 start+66，所以只需再等 13ms，而不是完整 33ms
    QCOMPARE(wait, qint32{13});
    QCOMPARE(pacer.deadlineMs(), start + 66);
}

void TestPublishPacer::behindMoreThanOneInterval_realigns()
{
    PublishPacer pacer(30);
    const qint64 start = 3000;
    pacer.align(start);
    // 机器卡了 200ms 才完成这一拍：不应该连发好几拍去补，直接按整间隔重新起算
    const qint64 now = start + 200;
    const qint32 wait = pacer.waitAfter(now);
    QCOMPARE(wait, pacer.intervalMs());
    QCOMPARE(pacer.deadlineMs(), now + pacer.intervalMs());
}

void TestPublishPacer::tickOverranOneInterval_realignsInsteadOfBursting()
{
    PublishPacer pacer(30);
    const qint64 start = 4000;
    pacer.align(start);
    // 这一拍在 start+33 触发，但处理花了 60ms（> 一个间隔）：下一拍已经错过
    const qint64 now = start + 33 + 60;
    const qint32 wait = pacer.waitAfter(now);
    // 不能返回 1ms 连发补拍：重新对齐，等一个完整间隔
    QCOMPARE(wait, pacer.intervalMs());
    QCOMPARE(pacer.deadlineMs(), now + pacer.intervalMs());
}

void TestPublishPacer::wait_isNeverZero()
{
    PublishPacer pacer(30);
    pacer.align(0);
    // 恰好在截止时刻完成：仍要等一个正数毫秒，避免同一个事件循环里连发两次
    const qint32 wait = pacer.waitAfter(pacer.deadlineMs());
    QVERIFY(wait >= 1);
}

void TestPublishPacer::setMaxFps_clampsAndUpdatesInterval()
{
    PublishPacer pacer(30);
    pacer.setMaxFps(60);
    QCOMPARE(pacer.maxFps(), qint32{60});
    QCOMPARE(pacer.intervalMs(), qint32{16});
    pacer.setMaxFps(0);
    QCOMPARE(pacer.maxFps(), qint32{1});
    QVERIFY(pacer.intervalMs() >= 1);
}

QTEST_GUILESS_MAIN(TestPublishPacer)

#include "tst_publishpacer.moc"
