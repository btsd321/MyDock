/**
 * @file   tst_runningapps.cpp
 * @brief  RunningAppsMonitor / enumerateRunningWindows / activateWindow 的 GUI 冒烟测试。
 *
 * @details
 * 枚举用例只读，不启动、不关闭任何外部进程。
 * activateWindow 用例只操作本进程创建的 QWidget（最小化 → 恢复），不触碰外部进程。
 * 用例需要真实桌面会话，默认跳过，由 scripts/run-gui-tests-sandbox.ps1 在沙盒中开启。
 */
#include <QApplication>
#include <QSignalSpy>
#include <QWidget>

#include <QtTest/QtTest>

#include "win/input/RunningApps.hpp"

/**
 * @brief RunningApps 测试夹具。
 */
class RunningAppsTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief GUI 用例默认跳过，仅沙盒显式开启。
     */
    void initTestCase();

    /**
     * @brief 本进程的可切换窗口不应出现在快照里（dock 不给自己亮点）。
     */
    void enumerate_excludesOwnProcess();

    /**
     * @brief 快照中的每个窗口都应带非空路径键，且路径键集合与窗口列表一致。
     */
    void enumerate_snapshotIsConsistent();

    /**
     * @brief 启动后首次枚举即发出 processesChanged，停止后不再刷新。
     */
    void monitor_emitsOnStartAndStops();

    /**
     * @brief 空句柄必须直接失败并给出可读错误，不调用任何窗口 API。
     */
    void activateWindow_rejectsNullHandle();

    /**
     * @brief 最小化窗口能被恢复到正常状态（只断言恢复，不断言置前）。
     */
    void activateWindow_restoresMinimizedWindow();
};

void RunningAppsTest::initTestCase()
{
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
}

void RunningAppsTest::enumerate_excludesOwnProcess()
{
    QWidget window;
    window.setWindowTitle(QStringLiteral("my_dock RunningApps test window"));
    window.resize(240, 120);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    const quintptr own = static_cast<quintptr>(window.winId());
    const my_dock::win::RunningSnapshot snapshot = my_dock::win::enumerateRunningWindows();
    for (const my_dock::win::RunningWindow& running : snapshot.windows)
    {
        QVERIFY2(running.handle != own, "own process window must be excluded");
    }
}

void RunningAppsTest::enumerate_snapshotIsConsistent()
{
    const my_dock::win::RunningSnapshot snapshot = my_dock::win::enumerateRunningWindows();
    QSet<QString> keys;
    for (const my_dock::win::RunningWindow& running : snapshot.windows)
    {
        QVERIFY(running.handle != 0);
        QVERIFY(!running.pathKey.isEmpty());
        keys.insert(running.pathKey);
    }
    QCOMPARE(snapshot.pathKeys, keys);
    QCOMPARE(snapshot.nameKeys.size() <= snapshot.pathKeys.size(), true);
}

void RunningAppsTest::monitor_emitsOnStartAndStops()
{
    my_dock::win::RunningAppsMonitor monitor;
    QSignalSpy spy(&monitor, &my_dock::win::RunningAppsMonitor::processesChanged);

    QString error;
    QVERIFY2(monitor.start(&error), qPrintable(error));
    QVERIFY(monitor.isActive());
    // 首次枚举是异步的（QTimer::singleShot(0)），等待它在事件循环中完成
    QVERIFY(spy.wait(2000));
    QCOMPARE(spy.count(), 1);

    monitor.stop();
    QVERIFY(!monitor.isActive());
    spy.clear();
    monitor.refresh();
    QVERIFY(!spy.wait(600));
}

void RunningAppsTest::activateWindow_rejectsNullHandle()
{
    QString error;
    QVERIFY2(!my_dock::win::activateWindow(0, &error), "a null handle must never succeed");
    QVERIFY2(!error.isEmpty(), "failed activation must explain why");

    // 不传 error 也只能返回 false，不能因为没地方写错误信息就崩
    QVERIFY(!my_dock::win::activateWindow(0));
}

void RunningAppsTest::activateWindow_restoresMinimizedWindow()
{
    QWidget window;
    window.setWindowTitle(QStringLiteral("my_dock activateWindow test window"));
    window.resize(240, 120);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    window.showMinimized();
    QVERIFY2(window.isMinimized(), "test window must start minimized");

    QString error;
    const bool activated =
        my_dock::win::activateWindow(static_cast<quintptr>(window.winId()), &error);
    // 失败时 error 必须说明原因：否则调用方只剩一条无信息的日志
    if (!activated)
    {
        QVERIFY2(!error.isEmpty(), "failed activation must explain why");
    }

    // 只断言「恢复」，不断言「置前」：置前受 Windows 前台锁定约束，本进程是否被放行
    // 取决于当时的输入状态与沙盒会话，断言它会变成随环境波动的假失败。
    // 恢复走 ShowWindowAsync（异步投递请求），因此在 2 秒内等到窗口状态跟上来即可
    QTRY_VERIFY_WITH_TIMEOUT(!window.isMinimized(), 2000);
}

QTEST_MAIN(RunningAppsTest)

#include "tst_runningapps.moc"
