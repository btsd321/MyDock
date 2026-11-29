/**
 * @file   tst_appbar.cpp
 * @brief  AppBar 的 GUI 测试：预留在工作区、注销后恢复。
 *
 * @details
 * 用例会真实修改系统工作区，因此默认跳过，只在 Windows 沙盒中执行
 * （scripts/run-gui-tests-sandbox.ps1）。测试前后对比 SPI_GETWORKAREA，
 * 确认预留生效且注销后恢复原值。
 */
#include <windows.h>

#include <QApplication>
#include <QWidget>

#include <QtTest/QtTest>

#include "win/system/AppBar.hpp"

/**
 * @brief AppBar 测试夹具。
 */
class AppBarTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief GUI 用例默认跳过，仅沙盒显式开启。
     */
    void initTestCase();

    /**
     * @brief 注册并预留底部工作区后，工作区底边应上移；注销后恢复。
     */
    void reserve_and_detach_restores_work_area();
};

void AppBarTest::initTestCase()
{
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
}

void AppBarTest::reserve_and_detach_restores_work_area()
{
    RECT before{};
    QVERIFY2(SystemParametersInfoW(SPI_GETWORKAREA, 0, &before, 0) != 0, "SPI_GETWORKAREA failed");
    const qint32 beforeBottom = before.bottom;

    QWidget window;
    window.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
    window.resize(320, 72);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    my_dock::win::AppBar appBar;
    QVERIFY(appBar.attach(reinterpret_cast<HWND>(static_cast<quintptr>(window.winId()))));
    QVERIFY(appBar.isAttached());

    // 底部 AppBar：横向从 0 开始，高度 72，贴着当前工作区底边
    const QRect requested(0, beforeBottom - 72 + 1, 320, 72);
    QRect applied;
    QVERIFY2(appBar.reserve(requested, Qt::BottomEdge, &applied), "ABM_SETPOS failed");
    QCOMPARE(applied.height(), 72);

    RECT during{};
    QVERIFY(SystemParametersInfoW(SPI_GETWORKAREA, 0, &during, 0) != 0);
    // 工作区底边应至少上移 60 像素（留出任务栏/取整误差的余量）
    QVERIFY2(during.bottom <= beforeBottom - 60,
             qPrintable(
                 QStringLiteral("work area bottom %1 -> %2").arg(beforeBottom).arg(during.bottom)));

    appBar.detach();
    QVERIFY(!appBar.isAttached());

    RECT after{};
    QVERIFY(SystemParametersInfoW(SPI_GETWORKAREA, 0, &after, 0) != 0);
    QCOMPARE(after.bottom, beforeBottom);
}

QTEST_MAIN(AppBarTest)

#include "tst_appbar.moc"
