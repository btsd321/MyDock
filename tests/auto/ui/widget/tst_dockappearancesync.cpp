/**
 * @file   tst_dockappearancesync.cpp
 * @brief  外观转发记账的用例：首次必发、相同不重复、只改透明度也算变化。
 */

#include <QtTest>

#include "ui/dock/DockAppearanceSync.hpp"

using my_dock::ui::DockAppearanceState;
using my_dock::ui::DockAppearanceSync;

/**
 * @brief 记账器用例。
 */
class DockAppearanceSyncTest : public QObject
{
    Q_OBJECT

private slots:
    /// 首次必发、相同不重复、变化后再发
    void shouldPush_deduplicatesIdenticalStates();
};

void DockAppearanceSyncTest::shouldPush_deduplicatesIdenticalStates()
{
    DockAppearanceSync sync;
    const DockAppearanceState first{QStringLiteral("default"), DockAppearanceState::kFollowSkin,
                                    DockAppearanceState::kFollowSkin};
    QVERIFY(sync.shouldPush(first));

    sync.recordPush(first);
    QCOMPARE(sync.pushCount(), 1);
    QCOMPARE(sync.lastSkinId(), QStringLiteral("default"));
    QVERIFY(!sync.shouldPush(first));

    // 只改透明度也算变化
    const DockAppearanceState second{QStringLiteral("default"), DockAppearanceState::kFollowSkin,
                                     80};
    QVERIFY(sync.shouldPush(second));
    sync.recordPush(second);
    QCOMPARE(sync.pushCount(), 2);
    QCOMPARE(sync.lastSkinOpacity(), 80);
    QVERIFY(!sync.shouldPush(second));
}

QTEST_MAIN(DockAppearanceSyncTest)

#include "tst_dockappearancesync.moc"
