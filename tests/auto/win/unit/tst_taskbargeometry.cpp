/**
 * @file   tst_taskbargeometry.cpp
 * @brief  任务栏几何判定单元测试：四边、可见/自动隐藏位置、像素比换算与拒绝条件。
 *
 * @details
 * 纯函数 `win::classifyTaskbarRect()` 不认识显示器句柄，只吃任务栏与显示器的原生矩形，
 * 因此这里用固定数据覆盖四边、100/150/200% 像素比、贴边外侧（自动隐藏）与压在边内
 * （可见）两种位置，以及「不属于这块屏」的拒绝分支。
 */
#include <QtTest/QtTest>

#include "win/shell/Taskbar.hpp"

using my_dock::win::classifyTaskbarRect;
using my_dock::win::TaskbarMetrics;

class TaskbarGeometryTest : public QObject
{
    Q_OBJECT

private slots:
    void bottomEdge_visibleAndAutoHidden();
    void topEdge_visibleAndAutoHidden();
    void leftEdge_visibleAndAutoHidden();
    void rightEdge_visibleAndAutoHidden();
    void thickness_scalesWithDevicePixelRatio();
    void rejectsOtherMonitorAndStrayWindows();
    void rejectsInvalidInput();
};

namespace
{
/// 1920×1080 的原生显示器边界（任务栏在底边时高 48）。
QRect monitor()
{
    return QRect(0, 0, 1920, 1080);
}
}  // namespace

void TaskbarGeometryTest::bottomEdge_visibleAndAutoHidden()
{
    // 可见任务栏：压在显示器底边内
    const auto visible = classifyTaskbarRect(QRect(0, 1032, 1920, 48), monitor(), 1.0);
    QVERIFY(visible.has_value());
    QCOMPARE(visible->edge, Qt::BottomEdge);
    QCOMPARE(visible->thickness, 48);

    // 自动隐藏任务栏：整体被移到显示器下方，厚度不变
    const auto hidden = classifyTaskbarRect(QRect(0, 1080, 1920, 48), monitor(), 1.0);
    QVERIFY(hidden.has_value());
    QCOMPARE(hidden->edge, Qt::BottomEdge);
    QCOMPARE(hidden->thickness, 48);
}

void TaskbarGeometryTest::topEdge_visibleAndAutoHidden()
{
    const auto visible = classifyTaskbarRect(QRect(0, 0, 1920, 48), monitor(), 1.0);
    QVERIFY(visible.has_value());
    QCOMPARE(visible->edge, Qt::TopEdge);

    const auto hidden = classifyTaskbarRect(QRect(0, -48, 1920, 48), monitor(), 1.0);
    QVERIFY(hidden.has_value());
    QCOMPARE(hidden->edge, Qt::TopEdge);
}

void TaskbarGeometryTest::leftEdge_visibleAndAutoHidden()
{
    const auto visible = classifyTaskbarRect(QRect(0, 0, 48, 1080), monitor(), 1.0);
    QVERIFY(visible.has_value());
    QCOMPARE(visible->edge, Qt::LeftEdge);
    QCOMPARE(visible->thickness, 48);

    const auto hidden = classifyTaskbarRect(QRect(-48, 0, 48, 1080), monitor(), 1.0);
    QVERIFY(hidden.has_value());
    QCOMPARE(hidden->edge, Qt::LeftEdge);
}

void TaskbarGeometryTest::rightEdge_visibleAndAutoHidden()
{
    const auto visible = classifyTaskbarRect(QRect(1872, 0, 48, 1080), monitor(), 1.0);
    QVERIFY(visible.has_value());
    QCOMPARE(visible->edge, Qt::RightEdge);

    const auto hidden = classifyTaskbarRect(QRect(1920, 0, 48, 1080), monitor(), 1.0);
    QVERIFY(hidden.has_value());
    QCOMPARE(hidden->edge, Qt::RightEdge);
}

void TaskbarGeometryTest::thickness_scalesWithDevicePixelRatio()
{
    // 150%：原生 72px 对应 48 逻辑像素
    const auto at150 = classifyTaskbarRect(QRect(0, 1548, 2880, 72), QRect(0, 0, 2880, 1620), 1.5);
    QVERIFY(at150.has_value());
    QCOMPARE(at150->edge, Qt::BottomEdge);
    QCOMPARE(at150->thickness, 48);

    // 200%：原生 96px 对应 48 逻辑像素
    const auto at200 = classifyTaskbarRect(QRect(0, 2064, 3840, 96), QRect(0, 0, 3840, 2160), 2.0);
    QVERIFY(at200.has_value());
    QCOMPARE(at200->edge, Qt::BottomEdge);
    QCOMPARE(at200->thickness, 48);
}

void TaskbarGeometryTest::rejectsOtherMonitorAndStrayWindows()
{
    // 相邻显示器上的任务栏：与本屏沿边没有一半以上重叠
    QVERIFY(!classifyTaskbarRect(QRect(1920, 1032, 1920, 48), monitor(), 1.0).has_value());
    // 屏幕中间的普通窗口：不是任务栏形状的位置
    QVERIFY(!classifyTaskbarRect(QRect(600, 400, 800, 600), monitor(), 1.0).has_value());
    // 离底边太远：即使横向铺满也不能当成任务栏
    QVERIFY(!classifyTaskbarRect(QRect(0, 900, 1920, 48), monitor(), 1.0).has_value());
}

void TaskbarGeometryTest::rejectsInvalidInput()
{
    QVERIFY(!classifyTaskbarRect(QRect(), monitor(), 1.0).has_value());
    QVERIFY(!classifyTaskbarRect(QRect(0, 1032, 1920, 48), QRect(), 1.0).has_value());
    QVERIFY(!classifyTaskbarRect(QRect(0, 1032, 1920, 48), monitor(), 0.0).has_value());
    QVERIFY(!classifyTaskbarRect(QRect(0, 1032, 1920, 0), monitor(), 1.0).has_value());
}

QTEST_GUILESS_MAIN(TaskbarGeometryTest)

#include "tst_taskbargeometry.moc"
