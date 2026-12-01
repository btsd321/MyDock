/**
 * @file   tst_launchpadlayout.cpp
 * @brief  启动台网格几何计算的用例。
 *
 * @details
 * 四个约束各自钉住：
 * - 放置区按占比居中，窗口尺寸非法时结果无效；
 * - 图标边长被列宽压低时不会低于下限；
 * - 槽位叠加名称行高度，且不超过放置区宽度；
 * - 列数只由「放置区宽度 ÷ 槽位宽度」决定。
 */
#include <QtTest/QtTest>

#include "launcher/LaunchPadLayout.hpp"

namespace
{
using my_dock::launcher::computeLaunchPadLayout;
using my_dock::launcher::LaunchPadLayoutInput;

/**
 * @brief 造一份常规输入。
 * @param windowSize 窗口尺寸。
 * @return 80% 放置区、48px 图标、18px 名称行、100% 槽位倍率、4px/6px 内边距。
 */
LaunchPadLayoutInput makeInput(const QSize& windowSize)
{
    LaunchPadLayoutInput input;
    input.windowSize = windowSize;
    input.areaPercent = 80;
    input.iconExtent = 48;
    input.labelExtent = 18;
    input.cellSizePercent = 100;
    input.minIconSize = 32;
    input.cellPadH = 4;
    input.cellPadV = 6;
    return input;
}
}  // namespace

/**
 * @brief 网格几何用例。
 */
class LaunchPadLayoutTest : public QObject
{
    Q_OBJECT

private slots:
    void invalidWindowYieldsInvalidLayout();
    void areaIsCenteredAndScaled();
    void iconSizeIsClampedByColumnWidth();
    void cellKeepsRoomForLabel();
    void columnsFollowAreaWidth();
};

void LaunchPadLayoutTest::invalidWindowYieldsInvalidLayout()
{
    LaunchPadLayoutInput input = makeInput(QSize(0, 720));
    const auto layout = computeLaunchPadLayout(input);
    QVERIFY(!layout.isValid());
    QCOMPARE(layout.columns, 0);
}

void LaunchPadLayoutTest::areaIsCenteredAndScaled()
{
    const auto layout = computeLaunchPadLayout(makeInput(QSize(1000, 700)));
    // 80% 放置区：800×560，居中到 (100, 70)
    QCOMPARE(layout.gridArea, QRect(100, 70, 800, 560));
    QVERIFY(layout.isValid());
    // 图标 48 + 左右内边距 8 = 56，名称行之外还要留上下内边距
    QCOMPARE(layout.effectiveIconSize, 48);
    QCOMPARE(layout.cellSize.width(), 56);
    // 高度取「槽位边长 + 名称行」与「图标 + 上下内边距 + 名称行」的较大者：这里是后者
    QCOMPARE(layout.cellSize.height(), 48 + 6 * 2 + 18);
}

void LaunchPadLayoutTest::iconSizeIsClampedByColumnWidth()
{
    LaunchPadLayoutInput input = makeInput(QSize(60, 400));
    // 放置区宽 48：48 - 2×4 = 40 → 图标压到 40，仍不低于下限 32
    const auto layout = computeLaunchPadLayout(input);
    QCOMPARE(layout.effectiveIconSize, 40);

    input.windowSize = QSize(40, 400);
    // 放置区宽 32：32 - 8 = 24 → 触到下限 32（不会把图标压到 0）
    const auto narrow = computeLaunchPadLayout(input);
    QCOMPARE(narrow.effectiveIconSize, 32);
}

void LaunchPadLayoutTest::cellKeepsRoomForLabel()
{
    LaunchPadLayoutInput input = makeInput(QSize(1000, 700));
    input.labelExtent = 0;
    const auto withoutLabel = computeLaunchPadLayout(input);
    input.labelExtent = 40;
    const auto withLabel = computeLaunchPadLayout(input);
    // 名称行只加在高度上
    QCOMPARE(withLabel.cellSize.width(), withoutLabel.cellSize.width());
    QCOMPARE(withLabel.cellSize.height(), withoutLabel.cellSize.height() + 40);
}

void LaunchPadLayoutTest::columnsFollowAreaWidth()
{
    const auto layout = computeLaunchPadLayout(makeInput(QSize(1000, 700)));
    // 放置区 800 ÷ 格子 56 = 14 列（与条目数无关）
    QCOMPARE(layout.columns, 14);

    LaunchPadLayoutInput bigger = makeInput(QSize(1000, 700));
    bigger.cellSizePercent = 200;
    // 槽位翻倍到 96（48×2），列数随格子宽度减少
    QCOMPARE(computeLaunchPadLayout(bigger).columns, 800 / 96);
}

QTEST_GUILESS_MAIN(LaunchPadLayoutTest)
#include "tst_launchpadlayout.moc"
