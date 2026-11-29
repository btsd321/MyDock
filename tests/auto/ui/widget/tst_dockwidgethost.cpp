/**
 * @file   tst_dockwidgethost.cpp
 * @brief  小部件宿主缓存的用例：实例列表、全可见判定、隔离原因与在途新增去重。
 *
 * @details
 * 「连点两次同一个类型不能发两条 widget.add」这条规则以前只能在真机上试；
 * 缓存抽出来之后在这里逐条钉住。
 */

#include <QtTest>

#include "ui/dock/DockWidgetHost.hpp"

using my_dock::ui::DockWidgetHost;
using my_dock::widgets::WidgetInstance;
using my_dock::widgets::WidgetType;

namespace
{
/**
 * @brief 造一个实例记录。
 * @param type 小部件类型。
 * @param visible 是否可见。
 * @param quarantined 是否被隔离。
 * @return 实例记录。
 */
WidgetInstance makeInstance(WidgetType type, bool visible, bool quarantined = false)
{
    WidgetInstance instance;
    instance.id = QStringLiteral("w-%1").arg(static_cast<qint32>(type));
    instance.type = type;
    instance.visible = visible;
    instance.quarantined = quarantined;
    return instance;
}
}  // namespace

/**
 * @brief 宿主缓存用例。
 */
class DockWidgetHostTest : public QObject
{
    Q_OBJECT

private slots:
    /// 状态缓存：只有 Ready 才算就绪
    void state_readyOnlyWhenHandshakeDone();

    /// 全可见判定：空列表为 false，混合为 false，全 true 才为 true
    void allVisible_requiresNonEmptyAndEveryVisible();

    /// 按类型找候选：跳过被隔离的实例
    void findVisibleCandidate_skipsQuarantined();

    /// 在途新增：同一类型只登记一次，结束后可再登记
    void beginAdd_deduplicatesUntilFinished();

    /// 宿主放弃时清空全部缓存
    void clearAll_dropsEverything();

    /// 隔离原因按实例记录
    void recordQuarantined_keepsReason();
};

void DockWidgetHostTest::state_readyOnlyWhenHandshakeDone()
{
    DockWidgetHost host;
    QVERIFY(!host.isReady());
    host.setState(DockWidgetHost::HostState::Starting);
    QVERIFY(!host.isReady());
    host.setState(DockWidgetHost::HostState::Ready);
    QVERIFY(host.isReady());
}

void DockWidgetHostTest::allVisible_requiresNonEmptyAndEveryVisible()
{
    DockWidgetHost host;
    QVERIFY(!host.allVisible());

    host.setInstances({makeInstance(WidgetType::Clock, true)});
    QVERIFY(host.allVisible());

    host.setInstances(
        {makeInstance(WidgetType::Clock, true), makeInstance(WidgetType::Weather, false)});
    QVERIFY(!host.allVisible());
}

void DockWidgetHostTest::findVisibleCandidate_skipsQuarantined()
{
    DockWidgetHost host;
    host.setInstances({makeInstance(WidgetType::Clock, true, true)});
    QVERIFY(host.findVisibleCandidate(WidgetType::Clock) == nullptr);

    host.setInstances({makeInstance(WidgetType::Clock, false, false)});
    const WidgetInstance* candidate = host.findVisibleCandidate(WidgetType::Clock);
    QVERIFY(candidate != nullptr);
    QVERIFY(!candidate->visible);
}

void DockWidgetHostTest::beginAdd_deduplicatesUntilFinished()
{
    DockWidgetHost host;
    QVERIFY(host.beginAdd(WidgetType::Clock));
    QVERIFY(host.isAddPending(WidgetType::Clock));
    QVERIFY(!host.beginAdd(WidgetType::Clock));

    // 同类型结束后可以重新登记（失败重试用例依赖这条）
    host.finishAdd(WidgetType::Clock);
    QVERIFY(!host.isAddPending(WidgetType::Clock));
    QVERIFY(host.beginAdd(WidgetType::Clock));

    // 不同类型互不影响
    QVERIFY(host.beginAdd(WidgetType::Weather));
    host.clearPendingAdds();
    QVERIFY(!host.isAddPending(WidgetType::Clock));
    QVERIFY(!host.isAddPending(WidgetType::Weather));
}

void DockWidgetHostTest::clearAll_dropsEverything()
{
    DockWidgetHost host;
    host.setInstances({makeInstance(WidgetType::Clock, true)});
    host.recordQuarantined(QStringLiteral("w-1"), QStringLiteral("crash"));
    QVERIFY(host.beginAdd(WidgetType::Clock));

    host.clearAll();
    QVERIFY(host.instances().isEmpty());
    QVERIFY(host.quarantineReasons().isEmpty());
    QVERIFY(!host.isAddPending(WidgetType::Clock));
}

void DockWidgetHostTest::recordQuarantined_keepsReason()
{
    DockWidgetHost host;
    host.recordQuarantined(QStringLiteral("w-1"), QStringLiteral("加载即崩溃"));
    QCOMPARE(host.quarantineReasons().value(QStringLiteral("w-1")), QStringLiteral("加载即崩溃"));
}

QTEST_MAIN(DockWidgetHostTest)

#include "tst_dockwidgethost.moc"
