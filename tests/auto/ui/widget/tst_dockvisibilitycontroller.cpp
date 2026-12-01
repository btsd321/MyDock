/**
 * @file   tst_dockvisibilitycontroller.cpp
 * @brief  自动隐藏状态机的用例：什么时候该收起、什么时候不能收起、免打扰怎么进出。
 *
 * @details
 * 这套判据以前埋在 `DockWindow` 里，只能靠 GUI 用例间接验证；抽成状态机之后在这里
 * 逐条钉住：自动隐藏开关、已隐藏、菜单打开、条目按下、几何未就绪、启动台占屏。
 */

#include <QtTest>

#include "ui/dock/DockVisibilityController.hpp"

using my_dock::ui::DockVisibilityController;

/**
 * @brief 状态机用例。
 */
class DockVisibilityTest : public QObject
{
    Q_OBJECT

private slots:
    /// 默认就绪时应当排队隐藏，并在延迟到期后发信号
    void scheduleHide_firesAfterDelay();

    /// 自动隐藏关闭 / 已隐藏 / 菜单打开 / 按下 / 几何未就绪 / 启动台占屏都不排队
    void shouldScheduleHide_matrix();

    /// 进入免打扰：取消待隐藏、置免打扰与「用户主动隐藏」
    void enterDoNotDisturb_cancelsAndMarks();

    /// 重新可见：清掉免打扰与「用户主动隐藏」
    void markShown_clearsDoNotDisturb();

    /// 关掉自动隐藏会取消已排队的隐藏
    void autoHideOff_cancelsPending();

    /// 菜单打开与条目按下都会取消已排队的隐藏
    void menuAndPress_cancelPending();

    /// 列表菜单打开期间不排队隐藏、并取消已排队的那次；关闭后恢复可排队
    void folderMenu_blocksAndCancelsPending();

    /// 免打扰 / 用户主动隐藏期间不再排队隐藏
    void doNotDisturb_blocksScheduling();

    /// 退出免打扰后恢复可排队，且不影响「用户主动隐藏」的既有语义
    void leaveDoNotDisturb_allowsSchedulingAgain();

    /// 延迟被夹到非负：负数不会变成「立刻触发」以外的行为
    void hideDelay_isClampedToZero();

    /// 外部拖拽压着 dock 期间不排队隐藏，并取消已排队的那次
    void externalDrag_blocksAndCancelsPending();

    /// 待执行隐藏可查询：排上为真、取消或到期后为假（贴边轮询靠它避免反复重启定时器）
    void isHidePending_tracksTimer();
};

void DockVisibilityTest::scheduleHide_firesAfterDelay()
{
    DockVisibilityController controller;
    controller.setHideDelayMs(10);
    QSignalSpy spy(&controller, &DockVisibilityController::hideTimerFired);

    QVERIFY(controller.scheduleHide());
    QTRY_COMPARE(spy.count(), 1);
}

void DockVisibilityTest::shouldScheduleHide_matrix()
{
    DockVisibilityController controller;
    QVERIFY(controller.shouldScheduleHide());

    controller.setAutoHide(false);
    QVERIFY(!controller.shouldScheduleHide());
    controller.setAutoHide(true);

    controller.setLaunchPadActive(true);
    QVERIFY(!controller.shouldScheduleHide());
    controller.setLaunchPadActive(false);

    controller.setGeometryReady(false);
    QVERIFY(!controller.shouldScheduleHide());
    controller.setGeometryReady(true);

    controller.setContextMenuOpen(true);
    QVERIFY(!controller.shouldScheduleHide());
    controller.setContextMenuOpen(false);

    // 条目按下不参与判定（按下开始就会 cancelHide，判定成立也排不进去）：
    // 这里断言「不因为按下而额外阻止」，避免以后误加一条死条件
    controller.setPressActive(true);
    QVERIFY(controller.shouldScheduleHide());
    controller.setPressActive(false);

    controller.markHidden();
    QVERIFY(!controller.shouldScheduleHide());
    controller.markShown();
    QVERIFY(controller.shouldScheduleHide());
}

void DockVisibilityTest::enterDoNotDisturb_cancelsAndMarks()
{
    DockVisibilityController controller;
    controller.setHideDelayMs(10);
    QSignalSpy spy(&controller, &DockVisibilityController::hideTimerFired);
    QVERIFY(controller.scheduleHide());

    controller.enterDoNotDisturb();
    QVERIFY(controller.isDoNotDisturb());
    QVERIFY(controller.isUserHidden());
    // 定时器已被取消：等足够久也不该收到「该收起」的信号
    QTest::qWait(40);
    QCOMPARE(spy.count(), 0);
}

void DockVisibilityTest::markShown_clearsDoNotDisturb()
{
    DockVisibilityController controller;
    controller.enterDoNotDisturb();
    controller.markHidden();
    QVERIFY(controller.isHidden());

    controller.markShown();
    QVERIFY(!controller.isHidden());
    QVERIFY(!controller.isDoNotDisturb());
    QVERIFY(!controller.isUserHidden());
}

void DockVisibilityTest::autoHideOff_cancelsPending()
{
    DockVisibilityController controller;
    controller.setHideDelayMs(10);
    QSignalSpy spy(&controller, &DockVisibilityController::hideTimerFired);
    QVERIFY(controller.scheduleHide());

    controller.setAutoHide(false);
    QTest::qWait(40);
    QCOMPARE(spy.count(), 0);
}

void DockVisibilityTest::menuAndPress_cancelPending()
{
    DockVisibilityController controller;
    controller.setHideDelayMs(10);
    QSignalSpy spy(&controller, &DockVisibilityController::hideTimerFired);

    QVERIFY(controller.scheduleHide());
    controller.setContextMenuOpen(true);
    QTest::qWait(40);
    QCOMPARE(spy.count(), 0);
    controller.setContextMenuOpen(false);

    QVERIFY(controller.scheduleHide());
    controller.setPressActive(true);
    QTest::qWait(40);
    QCOMPARE(spy.count(), 0);
}

void DockVisibilityTest::folderMenu_blocksAndCancelsPending()
{
    DockVisibilityController controller;
    controller.setHideDelayMs(10);
    QSignalSpy spy(&controller, &DockVisibilityController::hideTimerFired);

    // 打开列表菜单：撤销已排队的隐藏，且不再排队
    QVERIFY(controller.scheduleHide());
    controller.setFolderMenuOpen(true);
    QTest::qWait(40);
    QCOMPARE(spy.count(), 0);
    QVERIFY(!controller.isHidePending());
    QVERIFY(!controller.shouldScheduleHide());
    QVERIFY(!controller.scheduleHide());

    // 再打开一条普通右键菜单也不影响：两条判据互不依赖
    controller.setContextMenuOpen(true);
    controller.setContextMenuOpen(false);
    QVERIFY(!controller.shouldScheduleHide());

    // 收起列表菜单后恢复可排队
    controller.setFolderMenuOpen(false);
    QVERIFY(controller.shouldScheduleHide());
    QVERIFY(controller.scheduleHide());
    QTRY_COMPARE(spy.count(), 1);
}

void DockVisibilityTest::doNotDisturb_blocksScheduling()
{
    DockVisibilityController controller;
    controller.enterDoNotDisturb();
    QVERIFY(!controller.shouldScheduleHide());
    QVERIFY(!controller.scheduleHide());
}

void DockVisibilityTest::leaveDoNotDisturb_allowsSchedulingAgain()
{
    DockVisibilityController controller;
    controller.enterDoNotDisturb();
    controller.leaveDoNotDisturb();
    // 退出免打扰只清免打扰；「用户主动隐藏」仍由 markShown() 负责清
    QVERIFY(!controller.isDoNotDisturb());
    QVERIFY(controller.isUserHidden());
    QVERIFY(!controller.shouldScheduleHide());

    controller.markShown();
    QVERIFY(controller.shouldScheduleHide());
}

void DockVisibilityTest::hideDelay_isClampedToZero()
{
    DockVisibilityController controller;
    controller.setHideDelayMs(-100);
    QCOMPARE(controller.hideDelayMs(), 0);
    // 0 延迟仍然要经过事件循环，不应在 scheduleHide() 里同步发信号
    QSignalSpy spy(&controller, &DockVisibilityController::hideTimerFired);
    QVERIFY(controller.scheduleHide());
    QCOMPARE(spy.count(), 0);
    QTRY_COMPARE(spy.count(), 1);
}
void DockVisibilityTest::externalDrag_blocksAndCancelsPending()
{
    DockVisibilityController controller;
    controller.setHideDelayMs(10);
    QSignalSpy spy(&controller, &DockVisibilityController::hideTimerFired);

    // 已经排上的隐藏必须被撤销：拖拽压上来时 dock 滑走，用户就没有可释放的目标
    QVERIFY(controller.scheduleHide());
    controller.setExternalDragActive(true);
    QVERIFY(controller.isExternalDragActive());
    QVERIFY(!controller.shouldScheduleHide());
    QVERIFY(!controller.scheduleHide());
    QTest::qWait(40);
    QCOMPARE(spy.count(), 0);

    // 拖离后恢复可排队（拖放分支随后自己调 scheduleHide，状态机只负责放行）
    controller.setExternalDragActive(false);
    QVERIFY(!controller.isExternalDragActive());
    QVERIFY(controller.shouldScheduleHide());
    QVERIFY(controller.scheduleHide());
    QTRY_COMPARE(spy.count(), 1);
}
void DockVisibilityTest::isHidePending_tracksTimer()
{
    DockVisibilityController controller;
    controller.setHideDelayMs(50);
    QVERIFY(!controller.isHidePending());

    QVERIFY(controller.scheduleHide());
    QVERIFY(controller.isHidePending());

    controller.cancelHide();
    QVERIFY(!controller.isHidePending());

    // 到期触发后也不再是「待执行」
    QVERIFY(controller.scheduleHide());
    QTRY_VERIFY_WITH_TIMEOUT(!controller.isHidePending(), 1000);
}

QTEST_MAIN(DockVisibilityTest)

#include "tst_dockvisibilitycontroller.moc"
