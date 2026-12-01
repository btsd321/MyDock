/**
 * @file   tst_magnifycursor.cpp
 * @brief  放大光标换算（span / value）的几何用例。
 *
 * @details
 * 光标位置决定放大峰值在哪，两个数都必须是「屏幕坐标 → 主轴距离」的纯几何：
 * - span 取首图标起点到末图标终点，竖直停靠换成 y；
 * - value 以静止矩形的左上角为原点，扫出条外时夹到两端而不是返回负值；
 * - 空列表或静止矩形为空时返回 -1，调用方据此把强度压到 0。
 */
#include <QtTest/QtTest>

#include "dock/DockLayout.hpp"
#include "dock/MagnifyCursor.hpp"

namespace
{
using my_dock::dock::DockLayout;
using my_dock::dock::magnifyCursorSpan;
using my_dock::dock::magnifyCursorValue;
}  // namespace

/**
 * @brief 放大光标换算用例。
 */
class MagnifyCursorTest : public QObject
{
    Q_OBJECT

private slots:
    void spanCoversIconsForBothOrientations();
    void spanIsZeroWithoutIcons();
    void valueUsesRestRectAsOrigin();
    void valueClampsToEnds();
    void valueIsNegativeWithoutGeometry();
};

void MagnifyCursorTest::spanCoversIconsForBothOrientations()
{
    const DockLayout horizontal;
    // 三个图标：首图标 x ∈ [16,64)，末图标 x ∈ [136,184) → span = 184 - 16 = 168
    QCOMPARE(magnifyCursorSpan(horizontal, 3), 168.0);

    DockLayout vertical;
    vertical.setOrientation(Qt::Vertical);
    QCOMPARE(magnifyCursorSpan(vertical, 3), 168.0);
}

void MagnifyCursorTest::spanIsZeroWithoutIcons()
{
    const DockLayout layout;
    QCOMPARE(magnifyCursorSpan(layout, 0), 0.0);
}

void MagnifyCursorTest::valueUsesRestRectAsOrigin()
{
    const DockLayout layout;
    // 静止矩形左上角放在 (100, 200)；指针在首图标起点处 → 光标 0
    const QRect rest(100, 200, 400, 80);
    QCOMPARE(magnifyCursorValue(layout, 3, rest, QPoint(116, 260)), 0.0);
    // 指针再往右 40px → 光标 40
    QCOMPARE(magnifyCursorValue(layout, 3, rest, QPoint(156, 260)), 40.0);
}

void MagnifyCursorTest::valueClampsToEnds()
{
    const DockLayout layout;
    const QRect rest(0, 0, 400, 80);
    // 条左侧与右侧之外都夹到两端
    QCOMPARE(magnifyCursorValue(layout, 3, rest, QPoint(-500, 40)), 0.0);
    QCOMPARE(magnifyCursorValue(layout, 3, rest, QPoint(5000, 40)), 168.0);
}

void MagnifyCursorTest::valueIsNegativeWithoutGeometry()
{
    const DockLayout layout;
    // 没有条目、或静止矩形为空：调用方据此停表
    QCOMPARE(magnifyCursorValue(layout, 0, QRect(0, 0, 400, 80), QPoint(10, 10)), -1.0);
    QCOMPARE(magnifyCursorValue(layout, 3, QRect(), QPoint(10, 10)), -1.0);
}

QTEST_GUILESS_MAIN(MagnifyCursorTest)
#include "tst_magnifycursor.moc"
