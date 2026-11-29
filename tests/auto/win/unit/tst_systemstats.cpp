/**
 * @file   tst_systemstats.cpp
 * @brief  SystemStatsSampler 单元测试：真实只读采样、盘符切换与逐接口求差规则。
 *
 * @details
 * 用例只调用只读系统查询（`GetSystemTimes` / `GlobalMemoryStatusEx` /
 * `GetDiskFreeSpaceExW` / `GetIfTable2`），不修改任何系统状态。
 * 断言只覆盖「在任何机器上都成立」的区间（0–100、已用 ≤ 总量等），
 * 不与本机当前负载挂钩，因此在共享机器与沙盒里都能跑。
 *
 * 「网卡集合变化不产生速率尖峰」那条规则被抽成了纯函数 `interfaceOctetDeltas()`，
 * 这里用构造的接口表做确定性断言，不依赖真实网卡的插拔。
 */
#include <QFileInfo>
#include <QHash>
#include <QString>

#include <QtTest/QtTest>

#include "win/system/SystemStats.hpp"

namespace
{
/**
 * @brief 取本机系统盘盘符（通常 `C:`）。
 * @return 形如 `"C:"` 的盘符，取不到环境变量时退回 `"C:"`。
 */
QString systemDrive()
{
    return qEnvironmentVariable("SystemDrive", QStringLiteral("C:"));
}

/**
 * @brief 找一个本机确实不存在的盘符。
 * @return 盘符；本机盘符全被占用时返回空串。
 * @note 盘符分布因机器而异，逐个探测而不是写死 `Q:`。
 */
QString firstMissingDrive()
{
    for (const char letter : {'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z'})
    {
        const QString candidate = QStringLiteral("%1:").arg(QChar::fromLatin1(letter));
        if (!QFileInfo::exists(candidate + QLatin1Char('\\')))
        {
            return candidate;
        }
    }
    return {};
}
}  // namespace

/**
 * @brief SystemStats 测试夹具。
 */
class SystemStatsTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 首次采样没有差值基准：CPU 与速率为 0，两个有效位都是 false。
     */
    void sample_firstCall_ratesInvalid();

    /**
     * @brief 连续两次采样后两个有效位为 true，CPU 落在 0–100，速率不超过物理上限。
     */
    void sample_secondCall_ratesValidAndInRange();

    /**
     * @brief 网络：停刷超过 2 倍采样周期后第一帧只更新基线，第二帧恢复。
     */
    void sample_networkAfterLongPause_firstFrameInvalidThenRecovers();

    /**
     * @brief CPU：停刷超过 2 倍采样周期后第一帧只更新基线，第二帧恢复。
     */
    void sample_cpuAfterLongPause_firstFrameInvalidThenRecovers();

    /**
     * @brief 内存总量大于 0，已用不超过总量。
     */
    void sample_memory_isSane();

    /**
     * @brief 系统盘容量大于 0，已用不超过容量。
     */
    void sample_systemDrive_hasCapacity();

    /**
     * @brief `setDisk()` 切换盘符对下一次采样生效，`disk()` 原样返回设置值。
     */
    void sample_setDisk_switchesTarget();

    /**
     * @brief 盘符不存在时磁盘项为 0，但内存等绝对量仍然有效、不崩溃。
     */
    void sample_missingDrive_reportsZero();

    /**
     * @brief 空盘符表示不统计磁盘，两项都为 0。
     */
    void sample_emptyDisk_skipsDiskStats();

    /**
     * @brief 逐接口求差：同名接口按差值累加。
     */
    void interfaceDeltas_sumsPerInterfaceDifference();

    /**
     * @brief 本次新出现的接口首次只贡献 0，不能把历史累计字节算成一帧流量。
     */
    void interfaceDeltas_newInterfaceContributesZero();

    /**
     * @brief 上次有、本次消失的接口不再参与求和。
     */
    void interfaceDeltas_removedInterfaceIsDropped();

    /**
     * @brief 单接口计数器回退（回绕 / 重置）时该接口按 0 计，其它接口照常。
     */
    void interfaceDeltas_regressedCounterCountsAsZero();
};

void SystemStatsTest::sample_firstCall_ratesInvalid()
{
    my_dock::win::SystemStatsSampler sampler(systemDrive());
    const my_dock::win::SystemStatsSample first = sampler.sample();

    QVERIFY(!first.cpuPercentValid);
    QVERIFY(!first.ratesValid);
    QVERIFY(qFuzzyIsNull(first.cpuPercent));
    QCOMPARE(first.rxBytesPerSecond, quint64(0));
    QCOMPARE(first.txBytesPerSecond, quint64(0));
    // 内存与磁盘是绝对量，首次采样就该有有效值
    QVERIFY(first.memoryValid);
    QVERIFY(first.diskValid);
    QVERIFY(first.memoryTotalBytes > 0);
}

void SystemStatsTest::sample_secondCall_ratesValidAndInRange()
{
    my_dock::win::SystemStatsSampler sampler;
    const my_dock::win::SystemStatsSample first = sampler.sample();
    QVERIFY(!first.cpuPercentValid);
    QVERIFY(!first.ratesValid);

    // 让差值区间覆盖一段真实时间：速率按 QElapsedTimer 换算，不等也能算，
    // 但等 200 ms 更接近小部件的 1 Hz 节奏
    QTest::qWait(200);
    const my_dock::win::SystemStatsSample second = sampler.sample();

    QVERIFY(second.cpuPercentValid);
    QVERIFY(second.ratesValid);
    QVERIFY(second.cpuPercent >= 0.0);
    QVERIFY(second.cpuPercent <= 100.0);
    // 速率是 quint64，类型本身保证非负；这里只挡明显不合理的值（100 GiB/s 以上）
    constexpr quint64 kSanityBytesPerSecond = 100ULL * 1024ULL * 1024ULL * 1024ULL;
    QVERIFY(second.rxBytesPerSecond < kSanityBytesPerSecond);
    QVERIFY(second.txBytesPerSecond < kSanityBytesPerSecond);
}

void SystemStatsTest::sample_networkAfterLongPause_firstFrameInvalidThenRecovers()
{
    my_dock::win::SystemStatsSampler sampler;
    sampler.sample();  // 建立基线
    QTest::qWait(50);
    QVERIFY(sampler.sample().ratesValid);  // 正常节奏下有效

    // 模拟小部件停刷 / 系统睡眠：等超过 2 倍采样周期，再采一次
    QTest::qWait(2 * my_dock::win::kExpectedSampleIntervalMs + 100);
    const my_dock::win::SystemStatsSample afterPause = sampler.sample();
    QVERIFY2(!afterPause.ratesValid,
             "长暂停后的第一帧必须只更新基线，否则会把停刷期间的平均流量当成瞬时速率");
    QCOMPARE(afterPause.rxBytesPerSecond, quint64(0));
    QCOMPARE(afterPause.txBytesPerSecond, quint64(0));

    // 紧接着的第二帧恢复正常
    QTest::qWait(100);
    QVERIFY2(sampler.sample().ratesValid, "长暂停后的第二帧应恢复有效速率");
}

void SystemStatsTest::sample_cpuAfterLongPause_firstFrameInvalidThenRecovers()
{
    my_dock::win::SystemStatsSampler sampler;
    sampler.sample();  // 建立基线
    QTest::qWait(50);
    QVERIFY(sampler.sample().cpuPercentValid);  // 正常节奏下有效

    // 与网络同样：间隔超过 2 倍采样周期时只更新基线
    QTest::qWait(2 * my_dock::win::kExpectedSampleIntervalMs + 100);
    const my_dock::win::SystemStatsSample afterPause = sampler.sample();
    QVERIFY2(!afterPause.cpuPercentValid,
             "长暂停后的第一帧必须只更新基线，否则会把整段空档的平均占用当成当前占用");
    QVERIFY(qFuzzyIsNull(afterPause.cpuPercent));

    QTest::qWait(100);
    QVERIFY2(sampler.sample().cpuPercentValid, "长暂停后的第二帧应恢复有效的 CPU 占用");
}

void SystemStatsTest::sample_memory_isSane()
{
    my_dock::win::SystemStatsSampler sampler;
    const my_dock::win::SystemStatsSample sample = sampler.sample();

    QVERIFY(sample.memoryValid);
    QVERIFY(sample.memoryTotalBytes > 0);
    QVERIFY(sample.memoryUsedBytes > 0);
    QVERIFY(sample.memoryUsedBytes <= sample.memoryTotalBytes);
}

void SystemStatsTest::sample_systemDrive_hasCapacity()
{
    const QString drive = systemDrive();
    my_dock::win::SystemStatsSampler sampler(drive);
    const my_dock::win::SystemStatsSample sample = sampler.sample();

    QVERIFY2(sample.diskValid, qPrintable(QStringLiteral("系统盘 %1 应有效").arg(drive)));
    QVERIFY2(sample.diskTotalBytes > 0,
             qPrintable(QStringLiteral("系统盘 %1 容量为 0").arg(drive)));
    QVERIFY(sample.diskUsedBytes <= sample.diskTotalBytes);
    QCOMPARE(sampler.disk(), drive);
}

void SystemStatsTest::sample_setDisk_switchesTarget()
{
    const QString missingDrive = firstMissingDrive();
    if (missingDrive.isEmpty())
    {
        QSKIP("本机盘符全部被占用，无法构造不存在的盘符");
    }

    const QString drive = systemDrive();
    my_dock::win::SystemStatsSampler sampler(drive);
    QVERIFY(sampler.sample().diskTotalBytes > 0);

    sampler.setDisk(missingDrive);
    QCOMPARE(sampler.disk(), missingDrive);
    const my_dock::win::SystemStatsSample missingSample = sampler.sample();
    QVERIFY(!missingSample.diskValid);
    QCOMPARE(missingSample.diskTotalBytes, quint64(0));

    sampler.setDisk(drive);
    QCOMPARE(sampler.disk(), drive);
    const my_dock::win::SystemStatsSample restoredSample = sampler.sample();
    QVERIFY(restoredSample.diskValid);
    QVERIFY(restoredSample.diskTotalBytes > 0);
}

void SystemStatsTest::sample_missingDrive_reportsZero()
{
    const QString missingDrive = firstMissingDrive();
    if (missingDrive.isEmpty())
    {
        QSKIP("本机盘符全部被占用，无法构造不存在的盘符");
    }

    my_dock::win::SystemStatsSampler sampler(missingDrive);
    const my_dock::win::SystemStatsSample sample = sampler.sample();

    QVERIFY2(!sample.diskValid, "不存在的盘符必须让 diskValid 为 false，与「未配置磁盘」区分开");
    QCOMPARE(sample.diskTotalBytes, quint64(0));
    QCOMPARE(sample.diskUsedBytes, quint64(0));
    // 盘符失效不影响其它字段
    QVERIFY(sample.memoryValid);
    QVERIFY(sample.memoryTotalBytes > 0);
}

void SystemStatsTest::sample_emptyDisk_skipsDiskStats()
{
    // 显式空串变量而不是 QString()：后者会构成最令人头痛的解析，
    // `SystemStatsSampler sampler(QString())` 实际声明的是一个函数
    const QString emptyDisk;
    my_dock::win::SystemStatsSampler sampler(emptyDisk);
    const my_dock::win::SystemStatsSample sample = sampler.sample();

    QVERIFY2(!sample.diskValid, "未配置磁盘时 diskValid 也应为 false，界面据此隐藏该项");
    QCOMPARE(sample.diskTotalBytes, quint64(0));
    QCOMPARE(sample.diskUsedBytes, quint64(0));
    QVERIFY(sample.memoryValid);
    QVERIFY(sample.memoryTotalBytes > 0);
}

void SystemStatsTest::interfaceDeltas_sumsPerInterfaceDifference()
{
    QHash<quint64, my_dock::win::InterfaceOctets> previous;
    previous.insert(1, {1000, 500});
    previous.insert(2, {200, 100});

    QHash<quint64, my_dock::win::InterfaceOctets> current;
    current.insert(1, {4000, 1500});
    current.insert(2, {300, 400});

    quint64 rxDelta = 0;
    quint64 txDelta = 0;
    my_dock::win::interfaceOctetDeltas(previous, current, rxDelta, txDelta);

    QCOMPARE(rxDelta, quint64(3000 + 100));
    QCOMPARE(txDelta, quint64(1000 + 300));
}

void SystemStatsTest::interfaceDeltas_newInterfaceContributesZero()
{
    QHash<quint64, my_dock::win::InterfaceOctets> previous;
    previous.insert(1, {1000, 1000});

    // 接口 2 是本次才出现的：它的 1 GiB 历史累计不能算成一帧流量
    QHash<quint64, my_dock::win::InterfaceOctets> current;
    current.insert(1, {1500, 1200});
    current.insert(2, {1024ULL * 1024ULL * 1024ULL, 2048ULL});

    quint64 rxDelta = 0;
    quint64 txDelta = 0;
    my_dock::win::interfaceOctetDeltas(previous, current, rxDelta, txDelta);

    QCOMPARE(rxDelta, quint64(500));
    QCOMPARE(txDelta, quint64(200));
}

void SystemStatsTest::interfaceDeltas_removedInterfaceIsDropped()
{
    QHash<quint64, my_dock::win::InterfaceOctets> previous;
    previous.insert(1, {1000, 1000});
    previous.insert(2, {500, 500});

    // 接口 2 消失了：它上次的基线不能用来凑出负差值或缺值
    QHash<quint64, my_dock::win::InterfaceOctets> current;
    current.insert(1, {1100, 1100});

    quint64 rxDelta = 0;
    quint64 txDelta = 0;
    my_dock::win::interfaceOctetDeltas(previous, current, rxDelta, txDelta);

    QCOMPARE(rxDelta, quint64(100));
    QCOMPARE(txDelta, quint64(100));
}

void SystemStatsTest::interfaceDeltas_regressedCounterCountsAsZero()
{
    QHash<quint64, my_dock::win::InterfaceOctets> previous;
    previous.insert(1, {5000, 5000});  // 这个接口的计数器被重置了
    previous.insert(2, {100, 100});

    QHash<quint64, my_dock::win::InterfaceOctets> current;
    current.insert(1, {10, 20});
    current.insert(2, {300, 400});

    quint64 rxDelta = 0;
    quint64 txDelta = 0;
    my_dock::win::interfaceOctetDeltas(previous, current, rxDelta, txDelta);

    // 接口 1 按 0 计，接口 2 正常：200 / 300
    QCOMPARE(rxDelta, quint64(200));
    QCOMPARE(txDelta, quint64(300));
}

QTEST_GUILESS_MAIN(SystemStatsTest)

#include "tst_systemstats.moc"
