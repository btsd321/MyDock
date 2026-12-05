/**
 * @file   tst_autohide.cpp
 * @brief  AutoHide 单元测试：隐藏几何与边缘唤出判定（四边）。
 */
#include <array>

#include <QtTest/QtTest>

#include "dock/AutoHide.hpp"

class AutoHideTest : public QObject
{
    Q_OBJECT

private slots:
    void computeRects_bottom_movesFullyOffScreen();
    void computeRects_bottom_preservesHorizontalGeometry();
    void computeRects_top_movesFullyOffScreen();
    void computeRects_left_movesFullyOffScreen();
    void computeRects_right_movesFullyOffScreen();
    void computeRects_bottom_ignoresTaskbarInset();
    void peekHiddenRect_bottom_keepsOnlyPeekInside();
    void shouldReveal_bottom_insideTriggerStrip();
    void shouldReveal_bottom_outsideTriggerStrip();
    void shouldReveal_top_insideTriggerStrip();
    void shouldReveal_left_insideTriggerStrip();
    void shouldReveal_right_insideTriggerStrip();
    void shouldReveal_blockedWhenFullscreenAppFocused();
    void revealZone_matchesShouldRevealOnAllEdges();
    void keepAliveZone_coversDockAndStripOnly();
    void keepAliveZone_bottomDockAboveTaskbar_keepsStripAlive();
    void reserveTaskbar_bottomInsetAtLeastThickness();
    void reserveTaskbar_keepsLargerExistingInset();
    void reserveTaskbar_ignoresOtherEdgesAndInvalidThickness();
    void reserveTaskbar_fallsBackWhenAreaWouldBecomeEmpty();
};

void AutoHideTest::computeRects_bottom_movesFullyOffScreen()
{
    const QRect screen(0, 0, 2560, 1440);
    const QRect visible(1180, 1368, 320, 72);
    const auto rects = my_dock::dock::AutoHide::computeRects(visible, screen, Qt::BottomEdge);
    QCOMPARE(rects.visible, visible);
    // 底边 1439 ⇒ 隐藏态顶部 = 1440：一行像素都不留在屏幕内
    QCOMPARE(rects.hidden.top(), 1440);
    QCOMPARE(rects.hidden.size(), visible.size());
    QVERIFY(!rects.hidden.intersects(screen));
}

void AutoHideTest::computeRects_bottom_preservesHorizontalGeometry()
{
    const QRect screen(0, 0, 2560, 1440);
    const QRect visible(640, 1000, 480, 72);
    const auto rects = my_dock::dock::AutoHide::computeRects(visible, screen, Qt::BottomEdge);
    QCOMPARE(rects.hidden.x(), visible.x());
    QCOMPARE(rects.hidden.width(), visible.width());
    QCOMPARE(rects.hidden.height(), visible.height());
}

void AutoHideTest::computeRects_top_movesFullyOffScreen()
{
    const QRect screen(0, 0, 2560, 1440);
    const QRect visible(640, 0, 320, 72);
    const auto rects = my_dock::dock::AutoHide::computeRects(visible, screen, Qt::TopEdge);
    // 顶边 0 ⇒ 隐藏态底部 = -1
    QCOMPARE(rects.hidden.bottom(), -1);
    QCOMPARE(rects.hidden.size(), visible.size());
    QVERIFY(!rects.hidden.intersects(screen));
    // 主轴（x）应保持不变
    QCOMPARE(rects.hidden.x(), visible.x());
}

void AutoHideTest::computeRects_left_movesFullyOffScreen()
{
    const QRect screen(0, 0, 2560, 1440);
    const QRect visible(0, 600, 72, 320);
    const auto rects = my_dock::dock::AutoHide::computeRects(visible, screen, Qt::LeftEdge);
    // 左边 0 ⇒ 隐藏态右侧 = -1
    QCOMPARE(rects.hidden.right(), -1);
    QCOMPARE(rects.hidden.size(), visible.size());
    QVERIFY(!rects.hidden.intersects(screen));
    // 主轴（y）应保持不变
    QCOMPARE(rects.hidden.y(), visible.y());
}

void AutoHideTest::computeRects_right_movesFullyOffScreen()
{
    const QRect screen(0, 0, 2560, 1440);
    const QRect visible(2488, 600, 72, 320);
    const auto rects = my_dock::dock::AutoHide::computeRects(visible, screen, Qt::RightEdge);
    // 右边 2559 ⇒ 隐藏态左侧 = 2560
    QCOMPARE(rects.hidden.left(), 2560);
    QCOMPARE(rects.hidden.size(), visible.size());
    QVERIFY(!rects.hidden.intersects(screen));
    // 主轴（y）应保持不变
    QCOMPARE(rects.hidden.y(), visible.y());
}

void AutoHideTest::computeRects_bottom_ignoresTaskbarInset()
{
    // 回归用例：底部任务栏把可用区域抬高 48px 时，隐藏目标仍必须越出物理屏底。
    // 旧实现按可用区域算，dock 会停在任务栏上沿；dock 是置顶窗口，
    // 于是整条压在任务栏上，看起来「只下沉了一点」
    const QRect screen(0, 0, 2560, 1440);
    const QRect workArea(0, 0, 2560, 1392);
    const QRect visible(1180, 1320, 320, 72);
    const auto rects = my_dock::dock::AutoHide::computeRects(visible, screen, Qt::BottomEdge);
    QVERIFY2(!rects.hidden.intersects(screen), "hidden dock must leave the physical screen");
    // 若按可用区域算，隐藏态顶部会是 1391，落在任务栏区域内
    QVERIFY2(rects.hidden.top() > workArea.bottom(), "hidden dock must clear the taskbar band");
}

void AutoHideTest::peekHiddenRect_bottom_keepsOnlyPeekInside()
{
    // 多屏相邻时的退路：隐藏目标不能整块落到隔壁屏，只留 kPeekPx 在自己屏内
    const QRect screen(0, 0, 2560, 1440);
    const QRect visible(1180, 1320, 320, 72);
    const QRect hidden = my_dock::dock::AutoHide::peekHiddenRect(visible, screen, Qt::BottomEdge);
    QCOMPARE(hidden.top(), screen.bottom() - my_dock::dock::AutoHide::kPeekPx + 1);
    QCOMPARE(hidden.size(), visible.size());
    QCOMPARE(hidden.x(), visible.x());
}

void AutoHideTest::shouldReveal_bottom_insideTriggerStrip()
{
    const QRect screen(0, 0, 2560, 1440);
    // bottom() = 1439, 触发条带 [1437, 1439]
    QVERIFY(!my_dock::dock::AutoHide::shouldReveal(QPoint(100, 1436), screen, Qt::BottomEdge));
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(100, 1437), screen, Qt::BottomEdge));
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(100, 1439), screen, Qt::BottomEdge));
}

void AutoHideTest::shouldReveal_bottom_outsideTriggerStrip()
{
    const QRect screen(0, 0, 2560, 1440);
    QVERIFY(!my_dock::dock::AutoHide::shouldReveal(QPoint(100, 1200), screen, Qt::BottomEdge));
    QVERIFY(!my_dock::dock::AutoHide::shouldReveal(QPoint(-5, 1439), screen, Qt::BottomEdge));
    QVERIFY(!my_dock::dock::AutoHide::shouldReveal(QPoint(2560, 1439), screen, Qt::BottomEdge));
}

void AutoHideTest::shouldReveal_top_insideTriggerStrip()
{
    const QRect screen(0, 0, 2560, 1440);
    // 触发条带 [0, 2]
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(100, 0), screen, Qt::TopEdge));
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(100, 2), screen, Qt::TopEdge));
    QVERIFY(!my_dock::dock::AutoHide::shouldReveal(QPoint(100, 3), screen, Qt::TopEdge));
}

void AutoHideTest::shouldReveal_left_insideTriggerStrip()
{
    const QRect screen(0, 0, 2560, 1440);
    // 触发条带 [0, 2]
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(0, 500), screen, Qt::LeftEdge));
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(2, 500), screen, Qt::LeftEdge));
    QVERIFY(!my_dock::dock::AutoHide::shouldReveal(QPoint(3, 500), screen, Qt::LeftEdge));
}

void AutoHideTest::shouldReveal_right_insideTriggerStrip()
{
    const QRect screen(0, 0, 2560, 1440);
    // right() = 2559, 触发条带 [2557, 2559]
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(2559, 500), screen, Qt::RightEdge));
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(2557, 500), screen, Qt::RightEdge));
    QVERIFY(!my_dock::dock::AutoHide::shouldReveal(QPoint(2556, 500), screen, Qt::RightEdge));
}

void AutoHideTest::shouldReveal_blockedWhenFullscreenAppFocused()
{
    const QRect screen(0, 0, 2560, 1440);
    // 光标落在唤出条带里，但前台是铺满屏幕的应用（游戏 / 全屏视频）：不自动唤出
    QVERIFY(
        !my_dock::dock::AutoHide::shouldReveal(QPoint(100, 1439), screen, Qt::BottomEdge, true));
    QVERIFY(!my_dock::dock::AutoHide::shouldReveal(QPoint(2559, 500), screen, Qt::RightEdge, true));
    // 前台不再是全屏应用后恢复唤出，显式传 false 与用默认参数等价
    QVERIFY(
        my_dock::dock::AutoHide::shouldReveal(QPoint(100, 1439), screen, Qt::BottomEdge, false));
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(QPoint(100, 1439), screen, Qt::BottomEdge));
}

void AutoHideTest::revealZone_matchesShouldRevealOnAllEdges()
{
    const QRect screen(0, 0, 2560, 1440);
    const std::array<Qt::Edge, 4> edges{Qt::BottomEdge, Qt::TopEdge, Qt::LeftEdge, Qt::RightEdge};
    const std::array<QPoint, 4> inside{QPoint(100, 1439), QPoint(100, 0), QPoint(0, 500),
                                       QPoint(2559, 500)};
    for (std::size_t index = 0; index < edges.size(); ++index)
    {
        const QRect zone = my_dock::dock::AutoHide::revealZone(screen, edges.at(index));
        // 条带沿边 3px，且与 shouldReveal() 的判定完全一致（后者的唯一实现就是它）
        QCOMPARE(zone, my_dock::dock::AutoHide::revealZone(screen, edges.at(index)));
        QVERIFY(zone.contains(inside.at(index)));
        QCOMPARE(my_dock::dock::AutoHide::shouldReveal(inside.at(index), screen, edges.at(index)),
                 zone.contains(inside.at(index)));
        const qint32 expectedThickness = my_dock::dock::AutoHide::kPeekPx;
        const bool horizontal = edges.at(index) == Qt::TopEdge || edges.at(index) == Qt::BottomEdge;
        QCOMPARE(horizontal ? zone.height() : zone.width(), expectedThickness);
    }
}

void AutoHideTest::keepAliveZone_coversDockAndStripOnly()
{
    const QRect screen(0, 0, 2560, 1440);
    // 底边 dock：可见矩形离屏幕底边还有 32px（任务栏区域）
    const QRect visible(1180, 1336, 320, 72);

    // 在 dock 上：保持
    QVERIFY(my_dock::dock::AutoHide::isInKeepAliveZone(QPoint(1300, 1400), visible, screen,
                                                       Qt::BottomEdge));
    // 离开 dock 但还贴在唤出条带里 [1437, 1439]：保持（否则唤出后会立刻缩回再唤出）
    QVERIFY(my_dock::dock::AutoHide::isInKeepAliveZone(QPoint(1300, 1438), visible, screen,
                                                       Qt::BottomEdge));
    // 条带以外、dock 以外：不再保持
    QVERIFY(!my_dock::dock::AutoHide::isInKeepAliveZone(QPoint(1300, 1436), visible, screen,
                                                        Qt::BottomEdge));
    // dock 所在水平范围之外、但仍在条带内：保持（条带是整条屏幕边）
    QVERIFY(my_dock::dock::AutoHide::isInKeepAliveZone(QPoint(10, 1439), visible, screen,
                                                       Qt::BottomEdge));
}

void AutoHideTest::keepAliveZone_bottomDockAboveTaskbar_keepsStripAlive()
{
    // 回归：贴边不动时唤出后 dock 停在任务栏上方，光标在条带里但不在 dock 上。
    // 保持判定必须为真，否则 leaveEvent 会排隐藏 → 收起 → 轮询再唤出 → 动画循环。
    const QRect screen(0, 0, 2560, 1440);
    const QRect visible(1574, 1330, 693, 101);
    const QPoint cursor(1920, 1439);  // 屏幕最底边，dock 底边在 1430
    QVERIFY(!visible.contains(cursor));
    QVERIFY(my_dock::dock::AutoHide::shouldReveal(cursor, screen, Qt::BottomEdge));
    QVERIFY(my_dock::dock::AutoHide::isInKeepAliveZone(cursor, visible, screen, Qt::BottomEdge));
}

void AutoHideTest::reserveTaskbar_bottomInsetAtLeastThickness()
{
    const QRect screen(0, 0, 2560, 1440);
    // 任务栏自动隐藏：可用区域 == 整屏，直接摆 dock 会压在任务栏弹出的位置上
    const QRect area = screen;
    const QRect reserved =
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::BottomEdge, Qt::BottomEdge, 48);
    QCOMPARE(reserved.bottom(), screen.bottom() - 48);
    // 主轴范围与另外三条边不受影响
    QCOMPARE(reserved.left(), area.left());
    QCOMPARE(reserved.right(), area.right());
    QCOMPARE(reserved.top(), area.top());

    // 其余三边同理：让位只发生在 dock 与任务栏共用的那条边
    const QRect top =
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::TopEdge, Qt::TopEdge, 40);
    QCOMPARE(top.top(), screen.top() + 40);
    const QRect left =
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::LeftEdge, Qt::LeftEdge, 60);
    QCOMPARE(left.left(), screen.left() + 60);
    const QRect right =
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::RightEdge, Qt::RightEdge, 60);
    QCOMPARE(right.right(), screen.right() - 60);
}

void AutoHideTest::reserveTaskbar_keepsLargerExistingInset()
{
    const QRect screen(0, 0, 2560, 1440);
    // 任务栏可见：可用区域已经让了 48；再让一次就会少掉两倍厚度
    const QRect area(0, 0, 2560, 1392);
    const QRect reserved =
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::BottomEdge, Qt::BottomEdge, 48);
    QCOMPARE(reserved, area);

    // 用户把任务栏调得更高（72）：取两者较大值，不会重复让位也不会少让
    const QRect taller =
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::BottomEdge, Qt::BottomEdge, 72);
    QCOMPARE(taller.bottom(), screen.bottom() - 72);
}

void AutoHideTest::reserveTaskbar_ignoresOtherEdgesAndInvalidThickness()
{
    const QRect screen(0, 0, 2560, 1440);
    const QRect area(0, 0, 2560, 1440);
    // 任务栏在底边、dock 在顶边：两条边不相干，区域原样返回
    QCOMPARE(my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::TopEdge, Qt::BottomEdge, 48),
             area);
    // 厚度未知 / 非法：不做任何让位
    QCOMPARE(
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::BottomEdge, Qt::BottomEdge, 0),
        area);
    QCOMPARE(
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::BottomEdge, Qt::BottomEdge, -10),
        area);
    // 空区域：不产生负尺寸
    const QRect empty;
    QCOMPARE(
        my_dock::dock::AutoHide::reserveTaskbar(empty, screen, Qt::BottomEdge, Qt::BottomEdge, 48),
        empty);
}

void AutoHideTest::reserveTaskbar_fallsBackWhenAreaWouldBecomeEmpty()
{
    // 区域只剩 40px 高、任务栏常态 48px：让位会把区域压成空矩形，
    // 此时必须退回为让位前的区域，宁可与任务栏重叠也不要让 dock 算出空窗口
    const QRect screen(0, 0, 100, 100);
    const QRect area(0, 60, 100, 40);
    const QRect reserved =
        my_dock::dock::AutoHide::reserveTaskbar(area, screen, Qt::BottomEdge, Qt::BottomEdge, 48);
    QCOMPARE(reserved, area);
}

QTEST_GUILESS_MAIN(AutoHideTest)

#include "tst_autohide.moc"
