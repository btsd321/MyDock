/**
 * @file   tst_modalscope.cpp
 * @brief  `ModalScope` 的占用 / 交还语义用例。
 *
 * @details
 * 这个守卫的价值全在「什么时候交还」上，因此逐条钉住：
 * - 构造时取消已排定的隐藏（否则隐藏会在对话框的嵌套事件循环里触发）；
 * - 作用域内 `isContextMenuOpen()` 为真，析构后恢复；
 * - 收尾回调在**交还之后**执行一次，且此时 `shouldScheduleHide()` 已经为真；
 * - 嵌套时内层析构不交还，只有最外层负责收尾。
 */
#include <QtTest/QtTest>

#include "ui/dock/DockVisibilityController.hpp"
#include "ui/dock/ModalScope.hpp"

namespace
{
using my_dock::ui::DockVisibilityController;
using my_dock::ui::ModalScope;

/**
 * @brief 把一个状态机调成「可以排隐藏」。
 * @param controller 待配置的状态机。
 * @note 状态机不可拷贝（内含定时器），因此按引用配置而不是按值返回。
 */
void makeController(DockVisibilityController& controller)
{
    controller.setAutoHide(true);
    controller.setGeometryReady(true);
}
}  // namespace

/**
 * @brief ModalScope 用例。
 */
class ModalScopeTest : public QObject
{
    Q_OBJECT

private slots:
    void constructorCancelsPendingHide();
    void occupancyIsHeldInsideScope();
    void finishRunsAfterRelease();
    void nestedScopesReleaseOnlyAtOutermost();
};

void ModalScopeTest::constructorCancelsPendingHide()
{
    DockVisibilityController controller;
    makeController(controller);
    QVERIFY(controller.scheduleHide());
    QVERIFY(controller.isHidePending());

    const ModalScope scope(controller, {});
    // 构造即取消：隐藏定时器不能在模态窗口的嵌套事件循环里触发
    QVERIFY(!controller.isHidePending());
}

void ModalScopeTest::occupancyIsHeldInsideScope()
{
    DockVisibilityController controller;
    makeController(controller);
    {
        const ModalScope scope(controller, {});
        QVERIFY(controller.isContextMenuOpen());
        QVERIFY(!controller.shouldScheduleHide());
    }
    QVERIFY(!controller.isContextMenuOpen());
    QVERIFY(controller.shouldScheduleHide());
}

void ModalScopeTest::finishRunsAfterRelease()
{
    DockVisibilityController controller;
    makeController(controller);
    qint32 runs = 0;
    bool scheduleAllowedInCallback = false;
    {
        const ModalScope scope(controller,
                               [&runs, &scheduleAllowedInCallback, &controller]()
                               {
                                   ++runs;
                                   scheduleAllowedInCallback = controller.shouldScheduleHide();
                               });
        QCOMPARE(runs, 0);
    }
    QCOMPARE(runs, 1);
    // 回调执行时占用已经交还：这正是「把补排隐藏写在回调里」能生效的原因
    QVERIFY(scheduleAllowedInCallback);
}

void ModalScopeTest::nestedScopesReleaseOnlyAtOutermost()
{
    DockVisibilityController controller;
    makeController(controller);
    qint32 outerRuns = 0;
    qint32 innerRuns = 0;
    {
        const ModalScope outer(controller,
                               [&outerRuns]()
                               {
                                   ++outerRuns;
                               });
        {
            const ModalScope inner(controller,
                                   [&innerRuns]()
                                   {
                                       ++innerRuns;
                                   });
            QVERIFY(controller.isContextMenuOpen());
        }
        // 内层退出：外层还在用，占用保持不变，内层的收尾也不该执行
        QVERIFY(controller.isContextMenuOpen());
        QCOMPARE(innerRuns, 0);
        QCOMPARE(outerRuns, 0);
    }
    QVERIFY(!controller.isContextMenuOpen());
    QCOMPARE(outerRuns, 1);
    // 内层作用域从未交还，它的收尾不执行（避免重复补排隐藏）
    QCOMPARE(innerRuns, 0);
}

QTEST_GUILESS_MAIN(ModalScopeTest)
#include "tst_modalscope.moc"
