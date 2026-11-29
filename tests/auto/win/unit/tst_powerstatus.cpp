/**
 * @file   tst_powerstatus.cpp
 * @brief  PowerStatus 单元测试：哨兵值换算（纯函数）+ 只读查询 + 事件监听器启停。
 *
 * @details
 * 换算规则用 `mapSystemPowerStatus()` 做**确定性单测**：输入是构造出来的
 * `SystemPowerStatus`，因此「无电池 / 未知 / 充电中 / 剩余时间为 0」这些分支
 * 不再依赖宿主有没有电池，也不会在 CI 上因为硬件不同而跳过。
 *
 * 只读查询与监听器只验证「能查、能装、能卸、不发假信号」，不触发任何电源事件，
 * 也不调用会改变系统状态的 API。
 */
#include <QString>

#include <QtTest/QtTest>

#include "win/system/PowerStatus.hpp"

namespace
{
/// `GetSystemPowerStatus` 的哨兵值，方便用例构造输入。
constexpr quint8 kAcOffline = 0;
constexpr quint8 kAcOnline = 1;
constexpr quint8 kAcUnknown = 255;
constexpr quint8 kFlagHigh = 1;
constexpr quint8 kFlagLow = 2;
constexpr quint8 kFlagCharging = 8;
constexpr quint8 kFlagNoBattery = 128;
constexpr quint8 kFlagUnknown = 255;
constexpr quint8 kPercentUnknown = 255;
constexpr quint32 kSecondsUnknown = 0xFFFFFFFF;

/**
 * @brief 构造一个「有电池、放电中、状态确定」的输入。
 * @param flag BatteryFlag。
 * @param percent 电量百分比。
 * @param seconds 剩余秒数。
 * @return 待映射的原始状态。
 */
my_dock::win::SystemPowerStatus makeStatus(quint8 flag, quint8 percent, quint32 seconds)
{
    my_dock::win::SystemPowerStatus status;
    status.acLineStatus = kAcOffline;
    status.batteryFlag = flag;
    status.batteryLifePercent = percent;
    status.batteryLifeTime = seconds;
    return status;
}
}  // namespace

/**
 * @brief PowerStatus 测试夹具。
 */
class PowerStatusTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 台式机（无电池）：电量与剩余时间都是 -1，交流电接通。
     */
    void map_noBattery_usesUnknownSentinels();

    /**
     * @brief 笔记本放电：电量与剩余秒数原样保留，交流电未接通。
     */
    void map_laptopOnBattery_keepsPercentAndSeconds();

    /**
     * @brief 充电中：charging 为 true，剩余时间不可信（-1），电量保留。
     */
    void map_charging_clearsRemainingSeconds();

    /**
     * @brief 标志位未知但电量已知：仍然认为有电池并保留电量（不能整条降级清零）。
     */
    void map_unknownFlagWithKnownPercent_keepsBattery();

    /**
     * @brief 剩余时间为 0 与 0xFFFFFFFF 都表示不可用，映射成 -1。
     */
    void map_zeroOrSentinelSeconds_mapToMinusOne();

    /**
     * @brief 剩余时间超出 `qint32` 上界时按未知处理，不能截断成负数或乱数。
     */
    void map_overflowingSeconds_mapsToMinusOne();

    /**
     * @brief `BatteryFlag` 同时带「无电池」与「充电中」位时，归一到「已接通电源、不充电」。
     */
    void map_noBatteryPlusChargingFlag_isNormalized();

    /**
     * @brief 全字段未知：按「无电池 + 接通交流电」处理，界面显示已接通电源。
     */
    void map_allUnknown_showsNoBattery();

    /**
     * @brief 越界电量（101）视为脏数据，映射成 -1。
     */
    void map_dirtyPercent_mapsToMinusOne();

    /**
     * @brief 100% 是合法边界值，必须保留。
     */
    void map_fullPercent_isKept();

    /**
     * @brief 真实查询结果各字段都在合法区间内。
     */
    void query_returnsSaneValues();

    /**
     * @brief 监听器构造后未启动，析构不崩溃。
     */
    void watcher_constructAndDestruct();

    /**
     * @brief 启动后处于活动状态，停止后不再活动，期间不应自发信号。
     */
    void watcher_startStop_doesNotEmitSpontaneously();

    /**
     * @brief 重复 start 幂等，重复 stop 无副作用。
     */
    void watcher_startAndStop_areIdempotent();

    /**
     * @brief 活动期间析构应自动卸载事件过滤器，不留悬垂指针。
     */
    void watcher_destroyWhileActive_doesNotCrash();
};

void PowerStatusTest::map_noBattery_usesUnknownSentinels()
{
    my_dock::win::SystemPowerStatus status;
    status.acLineStatus = kAcOnline;
    status.batteryFlag = kFlagNoBattery;
    status.batteryLifePercent = kPercentUnknown;
    status.batteryLifeTime = kSecondsUnknown;

    const my_dock::win::PowerStatusSample sample = my_dock::win::mapSystemPowerStatus(status);
    QVERIFY(!sample.hasBattery);
    QVERIFY(sample.acOnline);
    QVERIFY(!sample.charging);
    QCOMPARE(sample.percent, -1);
    QCOMPARE(sample.secondsRemaining, -1);
}

void PowerStatusTest::map_laptopOnBattery_keepsPercentAndSeconds()
{
    const my_dock::win::PowerStatusSample sample =
        my_dock::win::mapSystemPowerStatus(makeStatus(kFlagLow, 57, 3600));

    QVERIFY(sample.hasBattery);
    QVERIFY(!sample.acOnline);
    QVERIFY(!sample.charging);
    QCOMPARE(sample.percent, 57);
    QCOMPARE(sample.secondsRemaining, 3600);
}

void PowerStatusTest::map_charging_clearsRemainingSeconds()
{
    my_dock::win::SystemPowerStatus status =
        makeStatus(static_cast<quint8>(kFlagLow | kFlagCharging), 80, 7200);
    status.acLineStatus = kAcOnline;

    const my_dock::win::PowerStatusSample sample = my_dock::win::mapSystemPowerStatus(status);
    QVERIFY(sample.hasBattery);
    QVERIFY(sample.charging);
    QVERIFY(sample.acOnline);
    QCOMPARE(sample.percent, 80);
    // 充电中 Windows 给出的剩余时间不可信，一律 -1
    QCOMPARE(sample.secondsRemaining, -1);
}

void PowerStatusTest::map_unknownFlagWithKnownPercent_keepsBattery()
{
    my_dock::win::SystemPowerStatus status;
    status.acLineStatus = kAcOnline;
    status.batteryFlag = kFlagUnknown;
    status.batteryLifePercent = 42;
    status.batteryLifeTime = kSecondsUnknown;

    const my_dock::win::PowerStatusSample sample = my_dock::win::mapSystemPowerStatus(status);
    // 只有 128 才算「无电池」；255 是未知，电量已知说明确实有电池
    QVERIFY(sample.hasBattery);
    QCOMPARE(sample.percent, 42);
    QVERIFY(!sample.charging);
    QCOMPARE(sample.secondsRemaining, -1);
}

void PowerStatusTest::map_zeroOrSentinelSeconds_mapToMinusOne()
{
    QCOMPARE(my_dock::win::mapSystemPowerStatus(makeStatus(kFlagHigh, 50, 0)).secondsRemaining, -1);
    QCOMPARE(my_dock::win::mapSystemPowerStatus(makeStatus(kFlagHigh, 50, kSecondsUnknown))
                 .secondsRemaining,
             -1);
    QCOMPARE(my_dock::win::mapSystemPowerStatus(makeStatus(kFlagHigh, 50, 1)).secondsRemaining, 1);
}

void PowerStatusTest::map_overflowingSeconds_mapsToMinusOne()
{
    // 0x7FFFFFFF 是能塞进 qint32 的最大秒数（约 68 年），保留
    QCOMPARE(
        my_dock::win::mapSystemPowerStatus(makeStatus(kFlagHigh, 50, 0x7FFFFFFFU)).secondsRemaining,
        0x7FFFFFFF);
    // 再大就是脏数据：必须按未知处理，不能截断成负数
    QCOMPARE(
        my_dock::win::mapSystemPowerStatus(makeStatus(kFlagHigh, 50, 0x80000000U)).secondsRemaining,
        -1);
    QCOMPARE(
        my_dock::win::mapSystemPowerStatus(makeStatus(kFlagHigh, 50, 0xFFFFFFFEU)).secondsRemaining,
        -1);
}

void PowerStatusTest::map_noBatteryPlusChargingFlag_isNormalized()
{
    // 128 | 8 这种脏组合以前会得到「无电池 + 正在充电」的矛盾结果
    my_dock::win::SystemPowerStatus status = makeStatus(
        static_cast<quint8>(kFlagNoBattery | kFlagCharging), kPercentUnknown, kSecondsUnknown);
    status.acLineStatus = kAcOffline;

    const my_dock::win::PowerStatusSample sample = my_dock::win::mapSystemPowerStatus(status);
    QVERIFY(!sample.hasBattery);
    // 无电池时归一成「已接通电源、不充电」，
    // 否则界面会显示「电池 0% 充电中」，与「已接通电源」自相矛盾
    QVERIFY(sample.acOnline);
    QVERIFY(!sample.charging);
    QCOMPARE(sample.percent, -1);
    QCOMPARE(sample.secondsRemaining, -1);
}

void PowerStatusTest::map_allUnknown_showsNoBattery()
{
    my_dock::win::SystemPowerStatus status;
    status.acLineStatus = kAcUnknown;
    status.batteryFlag = kFlagUnknown;
    status.batteryLifePercent = kPercentUnknown;
    status.batteryLifeTime = kSecondsUnknown;

    const my_dock::win::PowerStatusSample sample = my_dock::win::mapSystemPowerStatus(status);
    // 未知按「接通交流电 + 无电池」处理：界面显示「已接通电源」比显示 0% 更接近事实
    QVERIFY(sample.acOnline);
    QVERIFY(!sample.hasBattery);
    QCOMPARE(sample.percent, -1);
    QCOMPARE(sample.secondsRemaining, -1);
}

void PowerStatusTest::map_dirtyPercent_mapsToMinusOne()
{
    QCOMPARE(my_dock::win::mapSystemPowerStatus(makeStatus(kFlagHigh, 101, 600)).percent, -1);
}

void PowerStatusTest::map_fullPercent_isKept()
{
    QCOMPARE(my_dock::win::mapSystemPowerStatus(makeStatus(kFlagHigh, 100, 600)).percent, 100);
}

void PowerStatusTest::query_returnsSaneValues()
{
    const my_dock::win::PowerStatusSample sample = my_dock::win::queryPowerStatus();
    qInfo() << "hasBattery" << sample.hasBattery << "acOnline" << sample.acOnline << "charging"
            << sample.charging << "percent" << sample.percent << "secondsRemaining"
            << sample.secondsRemaining;

    // percent：0–100 为有效值，-1 表示未知
    QVERIFY2(sample.percent == -1 || (sample.percent >= 0 && sample.percent <= 100),
             qPrintable(QStringLiteral("电量百分比越界：%1").arg(sample.percent)));
    // secondsRemaining：-1 表示未知，其余必须是正数
    QVERIFY2(sample.secondsRemaining == -1 || sample.secondsRemaining > 0,
             qPrintable(QStringLiteral("剩余时间非法：%1").arg(sample.secondsRemaining)));
    // 没电池就不该报告「正在充电」
    QVERIFY(sample.hasBattery || !sample.charging);
}

void PowerStatusTest::watcher_constructAndDestruct()
{
    my_dock::win::PowerStatusWatcher watcher;
    QVERIFY(!watcher.isActive());
    // 构造时已采样一次，字段语义与查询一致
    QCOMPARE(watcher.status().hasBattery, my_dock::win::queryPowerStatus().hasBattery);
}

void PowerStatusTest::watcher_startStop_doesNotEmitSpontaneously()
{
    my_dock::win::PowerStatusWatcher watcher;
    QSignalSpy spy(&watcher, &my_dock::win::PowerStatusWatcher::changed);

    QString error;
    QVERIFY2(watcher.start(&error), qPrintable(error));
    QVERIFY(watcher.isActive());

    // 测试期间不制造电源事件：start() 本身按契约不发 changed()
    QTest::qWait(100);
    QCOMPARE(spy.count(), 0);

    watcher.stop();
    QVERIFY(!watcher.isActive());
    QCOMPARE(spy.count(), 0);
}

void PowerStatusTest::watcher_startAndStop_areIdempotent()
{
    my_dock::win::PowerStatusWatcher watcher;
    QString error;
    QVERIFY2(watcher.start(&error), qPrintable(error));
    QVERIFY(watcher.start(&error));
    QVERIFY(watcher.isActive());

    watcher.stop();
    watcher.stop();
    QVERIFY(!watcher.isActive());
    // 停止后还能重新启动
    QVERIFY2(watcher.start(&error), qPrintable(error));
    QVERIFY(watcher.isActive());
    watcher.stop();
}

void PowerStatusTest::watcher_destroyWhileActive_doesNotCrash()
{
    {
        my_dock::win::PowerStatusWatcher watcher;
        QString error;
        QVERIFY2(watcher.start(&error), qPrintable(error));
        QVERIFY(watcher.isActive());
        // 离开作用域：析构必须卸载原生事件过滤器，随后的事件循环不应访问已销毁对象
    }
    QTest::qWait(50);
}

QTEST_GUILESS_MAIN(PowerStatusTest)

#include "tst_powerstatus.moc"
