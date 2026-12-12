/**
 * @file   tst_backdropframerate.cpp
 * @brief  BackdropFrameRate 单元测试：按刷新率挑「整数分之一」的帧率。
 *
 * @details
 * 30fps 内容在 120Hz 屏幕上应当是每 4 个刷新周期一帧；如果帧率与刷新率不成整数比，
 * 每帧在屏时长就会在 N / N+1 个周期之间来回跳（肉眼可见的微微一顿）。
 * 本用例锁住选择规则：优先取不超过上限的最高整除值，整除后太低则退回上限。
 */
#include <QTest>
#include <QtGlobal>

#include "wallpaper/common/geometry/BackdropFrameRate.hpp"

using my_dock::wallpaper::chooseBackdropFps;
using my_dock::wallpaper::kMinBackdropFps;
using my_dock::wallpaper::refreshPeriodsFor;

/**
 * @brief 帧率选择用例。
 */
class TestBackdropFrameRate : public QObject
{
    Q_OBJECT

private slots:
    void choose_commonRefreshRates();
    void choose_unknownRefresh_keepsLimit();
    void choose_nonDivisibleRefresh_picksLowerDivisor();
    void choose_tooLowDivisor_keepsLimit();
    void periods_reportIntegerRatio();
};

void TestBackdropFrameRate::choose_commonRefreshRates()
{
    // 120Hz：30/40/60 都能整除
    QCOMPARE(chooseBackdropFps(30, 120.0), qint32{30});
    QCOMPARE(chooseBackdropFps(60, 120.0), qint32{60});
    QCOMPARE(chooseBackdropFps(120, 120.0), qint32{120});
    QCOMPARE(chooseBackdropFps(45, 120.0), qint32{40});
    // 60Hz：30 是 1/2
    QCOMPARE(chooseBackdropFps(30, 60.0), qint32{30});
    QCOMPARE(chooseBackdropFps(24, 60.0), qint32{20});
    QCOMPARE(chooseBackdropFps(50, 60.0), qint32{30});
    // 59.94 / 119.88 这类带小数的刷新率也按整数帧率处理
    QCOMPARE(chooseBackdropFps(30, 59.94), qint32{30});
    QCOMPARE(chooseBackdropFps(60, 119.88), qint32{60});
}

void TestBackdropFrameRate::choose_unknownRefresh_keepsLimit()
{
    QCOMPARE(chooseBackdropFps(30, 0.0), qint32{30});
    QCOMPARE(chooseBackdropFps(60, -1.0), qint32{60});
}

void TestBackdropFrameRate::choose_nonDivisibleRefresh_picksLowerDivisor()
{
    // 144Hz：30 不整除（4.8 个周期），能整除且不超过 30 的最高值是 24（144/6）
    QCOMPARE(chooseBackdropFps(30, 144.0), qint32{24});
    // 165Hz：165/5 = 33 > 30；165/6 = 27.5 非整数；165/11 = 15 整除但就等于下限
    QCOMPARE(chooseBackdropFps(30, 165.0), qint32{kMinBackdropFps});
}

void TestBackdropFrameRate::choose_tooLowDivisor_keepsLimit()
{
    // 只有 15 以下才整除时（例如 200Hz 下 30fps 不整除，最小整除值是 20 → 仍可用）
    QCOMPARE(chooseBackdropFps(30, 200.0), qint32{25});
    // 上限本身低于下限时不做「整数比」改造，避免把画面压到看不下去
    QCOMPARE(chooseBackdropFps(10, 120.0), qint32{10});
}

void TestBackdropFrameRate::periods_reportIntegerRatio()
{
    QCOMPARE(refreshPeriodsFor(30, 120.0), qint32{4});
    QCOMPARE(refreshPeriodsFor(60, 120.0), qint32{2});
    QCOMPARE(refreshPeriodsFor(30, 60.0), qint32{2});
    // 不整除 / 刷新率未知：返回 0，调用方退回「按时间排拍」
    QCOMPARE(refreshPeriodsFor(30, 144.0), qint32{0});
    QCOMPARE(refreshPeriodsFor(30, 0.0), qint32{0});
    QCOMPARE(refreshPeriodsFor(0, 120.0), qint32{0});
}

QTEST_GUILESS_MAIN(TestBackdropFrameRate)

#include "tst_backdropframerate.moc"
