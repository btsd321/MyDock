/**
 * @file   tst_restartpolicy.cpp
 * @brief  `ipc::RestartPolicy` 的单元测试：退避档位、封顶、崩溃预算与窗口裁剪。
 *
 * @details 策略不读时钟，用例直接传毫秒时间戳，结果完全可复现。
 */

#include <QtTest>

#include "ipc/RestartPolicy.hpp"

using my_dock::ipc::RestartPolicy;

/**
 * @brief 重启策略用例集。
 */
class RestartPolicyTest final : public QObject
{
    Q_OBJECT

private slots:
    /// 默认参数：前两次都是 1 秒，之后 2、4、8、16 秒并封顶
    void defaultBackoffSequence();
    /// 预算按「超过」判定：第 6 次崩溃才耗尽
    void budgetExhaustedAfterSixthCrash();
    /// 窗口外的崩溃记录被裁掉
    void oldCrashesPruned();
    /// configure 清零记录并钳制非法参数
    void configureResetsAndClamps();
};

void RestartPolicyTest::defaultBackoffSequence()
{
    RestartPolicy policy;
    // 连续失败计数从 0 起步且被钳到至少 1 档，因此第一、二次都是起始间隔
    const QList<qint32> expected{1000, 1000, 2000, 4000, 8000, 16000, 16000};
    for (const qint32 delay : expected)
    {
        QCOMPARE(policy.nextBackoffMs(), delay);
    }
}

void RestartPolicyTest::budgetExhaustedAfterSixthCrash()
{
    RestartPolicy policy;
    for (qint32 index = 1; index <= 5; ++index)
    {
        policy.recordCrash(index * 1000);
        QVERIFY(!policy.budgetExhausted());
    }
    policy.recordCrash(6000);
    QVERIFY(policy.budgetExhausted());
    QCOMPARE(policy.crashCount(), static_cast<qsizetype>(6));
}

void RestartPolicyTest::oldCrashesPruned()
{
    RestartPolicy policy;
    policy.configure(10, 40, 1000, 2);
    policy.recordCrash(0);
    policy.recordCrash(100);
    policy.recordCrash(200);
    QVERIFY(policy.budgetExhausted());
    // 窗口 1000 ms：第 4 次在 1150 ms，0 与 100 两条已出窗口
    policy.recordCrash(1150);
    QCOMPARE(policy.crashCount(), static_cast<qsizetype>(2));
    QVERIFY(!policy.budgetExhausted());
}

void RestartPolicyTest::configureResetsAndClamps()
{
    RestartPolicy policy;
    policy.recordCrash(1);
    QCOMPARE(policy.nextBackoffMs(), 1000);
    policy.configure(0, -5, 0, -1);
    QCOMPARE(policy.crashCount(), static_cast<qsizetype>(0));
    // 起始间隔钳到 1，上限不低于起始间隔
    QCOMPARE(policy.nextBackoffMs(), 1);
    QCOMPARE(policy.nextBackoffMs(), 1);
    // 预算次数钳到 0：一次崩溃即耗尽
    policy.recordCrash(5);
    QVERIFY(policy.budgetExhausted());
}

QTEST_GUILESS_MAIN(RestartPolicyTest)
#include "tst_restartpolicy.moc"
