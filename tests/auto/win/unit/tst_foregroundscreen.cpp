/**
 * @file   tst_foregroundscreen.cpp
 * @brief  ForegroundScreen 单元测试：屏幕铺满判定的边界与容差、原生/逻辑像素换算。
 *
 * @details
 * `coversScreen()` 不认识窗口句柄，用固定矩形覆盖「正好铺满、比屏幕大、差 1~2 像素（容差
 * 内）、差 3 像素（容差外）、第二块屏偏移、空矩形」这些分支。
 * `foregroundCoversScreen()` 依赖真实前台窗口，这里只验证它会拒绝无效输入与明显不相干的屏幕
 * 矩形，前台窗口的真实判定留给手测（用例跑在开发机上时前台是终端，不确定）。
 */
#include <QCoreApplication>

#include <QtTest/QtTest>

#include "win/system/ForegroundScreen.hpp"

using my_dock::win::coversScreen;
using my_dock::win::foregroundCoversScreen;

class ForegroundScreenTest : public QObject
{
    Q_OBJECT

private slots:
    void coversScreen_exactAndLarger();
    void coversScreen_toleranceAllowsSmallGap();
    void coversScreen_secondMonitorOrigin();
    void coversScreen_rejectsPartialAndEmpty();
    void foregroundCoversScreen_rejectsInvalidInput();
};

namespace
{
/// 主显示器：2560×1600，原生坐标原点。
QRect primaryScreen()
{
    return QRect(0, 0, 2560, 1600);
}
}  // namespace

void ForegroundScreenTest::coversScreen_exactAndLarger()
{
    const QRect screen = primaryScreen();
    QVERIFY(coversScreen(screen, screen));
    // 横跨多屏的窗口在同一块屏上也算铺满
    QVERIFY(coversScreen(QRect(0, 0, 5120, 1600), screen));
    // 比屏幕大一圈（最大化窗口常见的不可见 resize 边框）
    QVERIFY(coversScreen(QRect(-8, -8, 2576, 1616), screen));
}

void ForegroundScreenTest::coversScreen_toleranceAllowsSmallGap()
{
    const QRect screen = primaryScreen();
    // 四边各内收 2 像素：默认容差 2 仍然算铺满
    QVERIFY(coversScreen(screen.adjusted(2, 2, -2, -2), screen));
    QVERIFY(coversScreen(screen.adjusted(2, 2, -2, -2), screen, 2));
    // 只差一条边 2 像素也接受
    QVERIFY(coversScreen(QRect(0, 0, 2560, 1598), screen, 2));
    // 内收 3 像素超出容差
    QVERIFY(!coversScreen(screen.adjusted(3, 3, -3, -3), screen, 2));
    // 容差传负数按 0 处理：差 1 像素就不算铺满
    QVERIFY(!coversScreen(screen.adjusted(1, 1, -1, -1), screen, -5));
}

void ForegroundScreenTest::coversScreen_secondMonitorOrigin()
{
    const QRect second(2560, 0, 1920, 1080);
    QVERIFY(coversScreen(second, second));
    // 主屏上的全屏窗口不覆盖第二块屏
    QVERIFY(!coversScreen(primaryScreen(), second));
    // 横跨两块屏、但右边缘还差几像素没到第二块屏右边：不算铺满（超出 2 像素容差）
    QVERIFY(!coversScreen(QRect(0, 0, 2560 + 1916, 1080), second));
    // 真正横跨过去就算铺满
    QVERIFY(coversScreen(QRect(0, 0, 2560 + 1920, 1080), second));
}

void ForegroundScreenTest::coversScreen_rejectsPartialAndEmpty()
{
    const QRect screen = primaryScreen();
    QVERIFY(!coversScreen(QRect(0, 0, 1280, 1600), screen));  // 只盖左半边
    QVERIFY(!coversScreen(QRect(0, 0, 2560, 800), screen));   // 只盖上半截
    QVERIFY(!coversScreen(QRect(), screen));
    QVERIFY(!coversScreen(screen, QRect()));
    QVERIFY(!coversScreen(QRect(QPoint(0, -1600), QSize(2560, 1600)), screen));  // 在屏幕上方
}

void ForegroundScreenTest::foregroundCoversScreen_rejectsInvalidInput()
{
    const quintptr ownProcessId = static_cast<quintptr>(QCoreApplication::applicationPid());
    // 无效输入直接判否，不去碰前台窗口
    QVERIFY(!foregroundCoversScreen(QRect(), 1.0, ownProcessId));
    QVERIFY(!foregroundCoversScreen(primaryScreen(), 0.0, ownProcessId));
    // 不存在的屏幕区域：前台窗口不可能铺满它
    QVERIFY(!foregroundCoversScreen(QRect(100000, 100000, 2560, 1600), 1.0, ownProcessId));
}

QTEST_GUILESS_MAIN(ForegroundScreenTest)

#include "tst_foregroundscreen.moc"
