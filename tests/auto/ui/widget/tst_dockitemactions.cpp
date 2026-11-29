/**
 * @file   tst_dockitemactions.cpp
 * @brief  条目列表纯操作的用例：追加、删除（含删空恢复默认）、替换、子条目增删。
 */

#include <QtTest>

#include "core/DockModel.hpp"
#include "ui/dock/DockItemActions.hpp"

using my_dock::core::DockChildItem;
using my_dock::core::DockItem;
using my_dock::core::ItemClass;
using my_dock::ui::DockItemActions;

namespace
{
/**
 * @brief 造一个条目。
 * @param id 标识。
 * @param itemClass 类型。
 * @return 条目。
 */
DockItem makeItem(const QString& id, ItemClass itemClass = ItemClass::App)
{
    DockItem item;
    item.id = id;
    item.name = id;
    item.itemClass = itemClass;
    item.target = QStringLiteral("C:/app.exe");
    return item;
}

/**
 * @brief 取列表里的 id 序列。
 * @param items 列表。
 * @return id 列表。
 */
QStringList idsOf(const QList<DockItem>& items)
{
    QStringList ids;
    for (const DockItem& item : items)
    {
        ids.append(item.id);
    }
    return ids;
}
}  // namespace

/**
 * @brief 纯操作用例。
 */
class DockItemActionsTest : public QObject
{
    Q_OBJECT

private slots:
    /// 追加到末尾
    void withItemAppended_appendsAtEnd();

    /// 删除一个条目只影响该下标
    void withItemRemoved_removesOnlyThatIndex();

    /// 删空时恢复默认图标集
    void withItemRemoved_restoresDefaultsWhenEmpty();

    /// 越界删除/替换原样返回
    void outOfRange_returnsInputUnchanged();

    /// 替换保留位置
    void withItemReplaced_keepsPosition();

    /// 子条目只能加/删在文件夹条目上，越界原样返回
    void childOperations_requireFolderAndValidIndex();
};

void DockItemActionsTest::withItemAppended_appendsAtEnd()
{
    const QList<DockItem> items = {makeItem(QStringLiteral("a"))};
    const QList<DockItem> result =
        DockItemActions::withItemAppended(items, makeItem(QStringLiteral("b")));
    QCOMPARE(idsOf(result), QStringList({QStringLiteral("a"), QStringLiteral("b")}));
    // 纯函数：不改入参
    QCOMPARE(items.size(), static_cast<qsizetype>(1));
}

void DockItemActionsTest::withItemRemoved_removesOnlyThatIndex()
{
    const QList<DockItem> items = {makeItem(QStringLiteral("a")), makeItem(QStringLiteral("b")),
                                   makeItem(QStringLiteral("c"))};
    const QList<DockItem> result = DockItemActions::withItemRemoved(items, 1);
    QCOMPARE(idsOf(result), QStringList({QStringLiteral("a"), QStringLiteral("c")}));
}

void DockItemActionsTest::withItemRemoved_restoresDefaultsWhenEmpty()
{
    const QList<DockItem> items = {makeItem(QStringLiteral("only"))};
    bool restoredDefaults = false;
    const QList<DockItem> result = DockItemActions::withItemRemoved(items, 0, &restoredDefaults);
    QVERIFY(restoredDefaults);
    QCOMPARE(result.size(), my_dock::core::DockModel::defaultItems().size());
    // 逐条比 id：只比长度发现不了「另一套同长度默认集」
    QCOMPARE(idsOf(result), idsOf(my_dock::core::DockModel::defaultItems()));
}

void DockItemActionsTest::outOfRange_returnsInputUnchanged()
{
    const QList<DockItem> items = {makeItem(QStringLiteral("a"))};
    bool restoredDefaults = true;
    QCOMPARE(idsOf(DockItemActions::withItemRemoved(items, 5, &restoredDefaults)),
             QStringList({QStringLiteral("a")}));
    QVERIFY(!restoredDefaults);
    QCOMPARE(idsOf(DockItemActions::withItemRemoved(items, -1)),
             QStringList({QStringLiteral("a")}));
    QCOMPARE(idsOf(DockItemActions::withItemReplaced(items, 3, makeItem(QStringLiteral("x")))),
             QStringList({QStringLiteral("a")}));
}

void DockItemActionsTest::withItemReplaced_keepsPosition()
{
    const QList<DockItem> items = {makeItem(QStringLiteral("a")), makeItem(QStringLiteral("b"))};
    DockItem replacement = makeItem(QStringLiteral("a"));
    replacement.name = QStringLiteral("改名");
    const QList<DockItem> result = DockItemActions::withItemReplaced(items, 0, replacement);
    QCOMPARE(idsOf(result), QStringList({QStringLiteral("a"), QStringLiteral("b")}));
    QCOMPARE(result.first().name, QStringLiteral("改名"));
}

void DockItemActionsTest::childOperations_requireFolderAndValidIndex()
{
    DockChildItem child;
    child.id = QStringLiteral("child-1");
    child.name = QStringLiteral("子条目");
    child.target = QStringLiteral("C:/Windows/System32/notepad.exe");

    // 非文件夹：原样返回
    const QList<DockItem> appItems = {makeItem(QStringLiteral("app"))};
    QCOMPARE(DockItemActions::withChildAppended(appItems, 0, child).size(),
             static_cast<qsizetype>(1));
    QVERIFY(DockItemActions::withChildAppended(appItems, 0, child).first().children.isEmpty());

    // 文件夹：可以加，再按下标删
    const QList<DockItem> folderItems = {makeItem(QStringLiteral("menu"), ItemClass::Folder)};
    const QList<DockItem> added = DockItemActions::withChildAppended(folderItems, 0, child);
    QCOMPARE(added.first().children.size(), static_cast<qsizetype>(1));

    const QList<DockItem> removed = DockItemActions::withChildRemoved(added, 0, 0);
    QVERIFY(removed.first().children.isEmpty());

    // 子条目下标越界：原样返回
    QCOMPARE(DockItemActions::withChildRemoved(added, 0, 3).first().children.size(),
             static_cast<qsizetype>(1));
}

QTEST_MAIN(DockItemActionsTest)

#include "tst_dockitemactions.moc"
