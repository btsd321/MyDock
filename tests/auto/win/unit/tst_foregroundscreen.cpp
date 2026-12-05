/**
 * @file   tst_foregroundscreen.cpp
 * @brief  ForegroundScreen 单元测试：铺满判定、普通最大化窗口排除、像素比换算。
 *
 * @details
 * - `coversScreen()` 用固定矩形覆盖「正好铺满、比屏幕大、差 1~2 像素（容差内）、
 *   差 3 像素（容差外）、第二块屏偏移、空矩形」这些分支；
 * - `isFullscreenAppWindow()` 覆盖「最大化 + 标题栏 = 普通窗口」与「无边框全屏」四种组合；
 * - `nativeScreenRect()` 覆盖 100% / 150% / 200% 像素比与无效输入。
 * `foregroundIsFullscreenApp()` 依赖真实前台窗口，这里只验证它会拒绝无效输入与明显不相干
 * 的屏幕矩形，真实前台判定留给手测（用例跑在开发机上时前台是终端，不确定）。
 */
#include <QCoreApplication>

#include <QtTest/QtTest>

#include "win/system/ForegroundScreen.hpp"

using my_dock::win::coversScreen;
using my_dock::win::foregroundIsFullscreenApp;
using my_dock::win::isFullscreenAppWindow;
using my_dock::win::nativeScreenRect;

class ForegroundScreenTest : public QObject
{
    Q_OBJECT

private slots:
    void coversScreen_exactAndLarger();
    void coversScreen_toleranceAllowsSmallGap();
    void coversScreen_secondMonitorOrigin();
    void coversScreen_rejectsPartialAndEmpty();
    void isFullscreenAppWindow_excludesMaximizedNormalWindow();
    void nativeScreenRect_scalesWithDevicePixelRatio();
    void foregroundIsFullscreenApp_rejectsInvalidInput();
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

void ForegroundScreenTest::isFullscreenAppWindow_excludesMaximizedNormalWindow()
{
    const QRect screen = primaryScreen();
    // 无边框全屏（游戏 / 全屏视频）：铺满 + 没有标题栏，且通常不是最大化状态
    QVERIFY(isFullscreenAppWindow(screen, screen, false, false));
    // 最大化的无边框全屏：没有标题栏，仍然算全屏应用
    QVERIFY(isFullscreenAppWindow(screen, screen, true, false));
    // 贴满屏幕但不是最大化、带标题栏：用户自己拉大的，按全屏处理
    QVERIFY(isFullscreenAppWindow(screen, screen, false, true));
    // 最大化 + 标题栏 = 普通窗口：任务栏自动隐藏 / 副屏没有任务栏时它也铺满整屏
    QVERIFY(!isFullscreenAppWindow(screen, screen, true, true));
    // 没铺满屏幕的一律不算
    QVERIFY(!isFullscreenAppWindow(QRect(0, 0, 1280, 800), screen, false, false));
    // 放宽容差也不会把普通最大化窗口当成全屏应用
    QVERIFY(!isFullscreenAppWindow(screen, screen, true, true, 8));
}

void ForegroundScreenTest::nativeScreenRect_scalesWithDevicePixelRatio()
{
    // 100%：原样
    QCOMPARE(nativeScreenRect(QRect(0, 0, 2560, 1600), 1.0), QRect(0, 0, 2560, 1600));
    // 150%：逻辑 1280×800 → 原生 1920×1200
    QCOMPARE(nativeScreenRect(QRect(0, 0, 1280, 800), 1.5), QRect(0, 0, 1920, 1200));
    // 200%：逻辑 1280×800 → 原生 2560×1600
    QCOMPARE(nativeScreenRect(QRect(0, 0, 1280, 800), 2.0), QRect(0, 0, 2560, 1600));
    // 副屏原点保持原生坐标，不随像素比缩放
    QCOMPARE(nativeScreenRect(QRect(2560, 0, 1280, 800), 2.0), QRect(2560, 0, 2560, 1600));
    // 无效输入返回空矩形
    QVERIFY(nativeScreenRect(QRect(), 1.5).isEmpty());
    QVERIFY(nativeScreenRect(QRect(0, 0, 2560, 1600), 0.0).isEmpty());
}

void ForegroundScreenTest::foregroundIsFullscreenApp_rejectsInvalidInput()
{
    const quintptr ownProcessId = static_cast<quintptr>(QCoreApplication::applicationPid());
    // 无效输入直接判否，不去碰前台窗口
    QVERIFY(!foregroundIsFullscreenApp(QRect(), 1.0, ownProcessId));
    QVERIFY(!foregroundIsFullscreenApp(primaryScreen(), 0.0, ownProcessId));
    // 不存在的屏幕区域：前台窗口不可能铺满它
    QVERIFY(!foregroundIsFullscreenApp(QRect(100000, 100000, 2560, 1600), 1.0, ownProcessId));
}

QTEST_GUILESS_MAIN(ForegroundScreenTest)

#include "tst_foregroundscreen.moc"
