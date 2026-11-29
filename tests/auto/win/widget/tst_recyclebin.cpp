/**
 * @file   tst_recyclebin.cpp
 * @brief  RecycleBin 单元测试：状态查询、系统双帧图标与监听器首次通知。
 *
 * @details
 * 只做只读查询，不创建可见窗口，可在宿主直接运行。
 * QIcon / QPixmap 需要 QGuiApplication，因此使用 QTEST_MAIN 而非 GUILESS。
 *
 * @warning 测试禁止调用 emptyRecycleBin：宿主上运行会真实清空用户回收站。
 */
#include <QSignalSpy>

#include <QtTest/QtTest>

#include "win/shell/RecycleBin.hpp"

/**
 * @brief RecycleBin 测试夹具。
 */
class RecycleBinTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 同步查询应成功，且计数与字节数不为负。
     */
    void query_returnsValidState();

    /**
     * @brief 空 / 满两帧系统图标都应能提取。
     */
    void stockIcon_bothFramesAvailable();

    /**
     * @brief 启动监听器后应在首次查询完成时发出 fullChanged，且与同步查询一致。
     */
    void monitor_emitsInitialState();

    /**
     * @brief stop() 后不再处于活动状态，refresh() 不应启动新查询。
     */
    void monitor_stopDeactivates();
};

void RecycleBinTest::query_returnsValidState()
{
    const my_dock::win::RecycleBinState state = my_dock::win::queryRecycleBin();
    QVERIFY(state.valid);
    QVERIFY(state.itemCount >= 0);
    QVERIFY(state.sizeBytes >= 0);
}

void RecycleBinTest::stockIcon_bothFramesAvailable()
{
    QVERIFY(!my_dock::win::recycleBinStockIcon(false).isNull());
    QVERIFY(!my_dock::win::recycleBinStockIcon(true).isNull());
}

void RecycleBinTest::monitor_emitsInitialState()
{
    my_dock::win::RecycleBinMonitor monitor;
    QSignalSpy spy(&monitor, &my_dock::win::RecycleBinMonitor::fullChanged);

    QString error;
    QVERIFY2(monitor.start(&error), qPrintable(error));
    QVERIFY(monitor.isActive());
    QVERIFY(spy.wait(5000));

    QVERIFY(monitor.isKnown());
    const bool expected = my_dock::win::queryRecycleBin().itemCount > 0;
    QCOMPARE(monitor.isFull(), expected);
    QCOMPARE(spy.first().at(0).toBool(), expected);
}

void RecycleBinTest::monitor_stopDeactivates()
{
    my_dock::win::RecycleBinMonitor monitor;
    QString error;
    QVERIFY2(monitor.start(&error), qPrintable(error));
    monitor.stop();
    QVERIFY(!monitor.isActive());

    // 停止后再刷新不应触发任何通知（首次查询可能仍在飞行，先等它结束）
    QSignalSpy spy(&monitor, &my_dock::win::RecycleBinMonitor::fullChanged);
    QTest::qWait(500);
    spy.clear();
    monitor.refresh();
    QVERIFY(!spy.wait(800));
}

QTEST_MAIN(RecycleBinTest)

#include "tst_recyclebin.moc"
