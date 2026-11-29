/**
 * @file   tst_magnifyframe.cpp
 * @brief  放大帧的矩形映射与命中映射用例。
 *
 * @details
 * 两个派生结论各自钉住：
 * - `frameItemRect()`：静止矩形先整体平移本帧位移，再按该条目的倍率 / 位移变换；
 * - `hitIndexAt()`：拖拽期间退回静止布局命中（可见间距里应判为 -1），其余情况按变换后矩形。
 */
#include <QtTest/QtTest>

#include "dock/MagnifyFrame.hpp"

namespace
{
using my_dock::dock::DockLayout;
using my_dock::dock::frameItemRect;
using my_dock::dock::hitIndexAt;
using my_dock::dock::MagnifyLayout;
}  // namespace

/**
 * @brief 放大帧映射用例。
 */
class MagnifyFrameTest : public QObject
{
    Q_OBJECT

private slots:
    void frameRectEqualsRestRectWithoutMagnify();
    void frameRectAppliesScaleAroundCenter();
    void frameRectAppliesLeadingShift();
    void hitFallsBackToRestGeometryWhileDragging();
    void hitUsesMagnifiedRectsOtherwise();
};

void MagnifyFrameTest::frameRectEqualsRestRectWithoutMagnify()
{
    const DockLayout layout;
    const MagnifyLayout frame;
    QCOMPARE(frameItemRect(layout, frame, 0, 1, 3), layout.iconRect(1, 3));
}

void MagnifyFrameTest::frameRectAppliesScaleAroundCenter()
{
    const DockLayout layout;
    MagnifyLayout frame;
    frame.scales = {1.0, 2.0, 1.0};
    const QRect rest = layout.iconRect(1, 3);
    const QRect scaled = frameItemRect(layout, frame, 0, 1, 3);
    QCOMPARE(scaled.width(), rest.width() * 2);
    QCOMPARE(scaled.center().x(), rest.center().x());
}

void MagnifyFrameTest::frameRectAppliesLeadingShift()
{
    const DockLayout layout;
    const MagnifyLayout frame;
    const QRect rest = layout.iconRect(0, 3);
    // 窗口为了两端增长整体平移了 7px：条目矩形跟着平移，尺寸不变
    const QRect shifted = frameItemRect(layout, frame, 7, 0, 3);
    QCOMPARE(shifted.x(), rest.x() + 7);
    QCOMPARE(shifted.width(), rest.width());
}

void MagnifyFrameTest::hitFallsBackToRestGeometryWhileDragging()
{
    const DockLayout layout;
    MagnifyLayout frame;
    frame.scales = {2.0, 2.0, 2.0};
    // 间距在两个图标之间：静止命中判为 -1（拖拽期间不允许「间距兜底到最近条目」）
    QCOMPARE(hitIndexAt(layout, frame, 0, QPoint(70, 40), 3, true), qsizetype(-1));
    QCOMPARE(hitIndexAt(layout, frame, 0, QPoint(40, 40), 3, true), qsizetype(0));
}

void MagnifyFrameTest::hitUsesMagnifiedRectsOtherwise()
{
    const DockLayout layout;
    const MagnifyLayout frame;
    // 未放大时按图标本体命中：中心命中，留白不命中
    QCOMPARE(hitIndexAt(layout, frame, 0, QPoint(100, 40), 3, false), qsizetype(1));
    QCOMPARE(hitIndexAt(layout, frame, 0, QPoint(20, 5), 3, false), qsizetype(-1));
}

QTEST_GUILESS_MAIN(MagnifyFrameTest)
#include "tst_magnifyframe.moc"
