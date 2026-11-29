/**
 * @file   tst_dockaction.cpp
 * @brief  右键菜单动作表的用例：给定上下文，断言「出现哪些动作、哪些可点」。
 *
 * @details
 * 菜单结构以前只能靠 GUI 用例点开真菜单来验证；动作表抽出来之后，这里用纯逻辑
 * 断言 id 序列，覆盖空白处、各类条目与回收站状态，避免再加菜单项时改坏顺序。
 */

#include <QStringList>
#include <QtTest>
#include <vector>

#include "core/DockItem.hpp"
#include "ui/dock/DockAction.hpp"

using my_dock::core::DockItem;
using my_dock::core::ItemClass;
using my_dock::ui::DockActionContext;
using my_dock::ui::DockActionId;
using my_dock::ui::dockActionName;
using my_dock::ui::isDockActionEnabled;
using my_dock::ui::isDockActionVisible;
using my_dock::ui::visibleDockActions;

namespace
{
/**
 * @brief 把动作 id 序列转成稳定名称序列，便于断言与失败时阅读。
 * @param context 上下文。
 * @return 名称列表。
 */
QStringList actionNames(const DockActionContext& context)
{
    QStringList names;
    for (const DockActionId id : visibleDockActions(context))
    {
        names.append(dockActionName(id));
    }
    return names;
}

/**
 * @brief 造一个指定类型的条目。
 * @param itemClass 条目类型。
 * @param target 目标；空串表示空文件夹菜单那类占位条目。
 * @param childCount 子条目数量。
 * @return 条目。
 */
DockItem makeItem(ItemClass itemClass, const QString& target = QStringLiteral("C:/app.exe"),
                  qint32 childCount = 0)
{
    DockItem item;
    item.id = QStringLiteral("item-1");
    item.name = QStringLiteral("条目");
    item.itemClass = itemClass;
    item.target = target;
    for (qint32 index = 0; index < childCount; ++index)
    {
        my_dock::core::DockChildItem child;
        child.id = QStringLiteral("child-%1").arg(index);
        child.name = QStringLiteral("子条目");
        child.target = QStringLiteral("C:/Windows/System32/notepad.exe");
        child.itemClass = ItemClass::App;
        item.children.append(child);
    }
    return item;
}
}  // namespace

/**
 * @brief 动作表用例。
 */
class DockActionTest : public QObject
{
    Q_OBJECT

private slots:
    /// 空白处：只有「添加图标 + Dock 组 + 启动台 + 退出」
    void blankArea_showsDockGroupOnly();

    /// 普通程序：打开 / 添加图标 / 删除图标 / 图标设置
    void appItem_showsFullIconGroup();

    /// 空文件夹菜单：没有「打开」，也不能删子条目
    void emptyFolder_hidesOpenAndRemoveChild();

    /// 有子条目的文件夹：多出「删除子条目…」
    void folderWithChildren_showsRemoveChild();

    /// 回收站：出现「清空回收站」，且已知为空时置灰、状态未知时可点
    void recycleBin_visibilityAndEnabled();

    /// 功能单例（电源 / 启动台）没有「图标设置」
    void singletons_hideIconSettings();

    /// 动作表里每个动作都有名字（防止新增枚举忘了映射）
    void everyActionHasName();
};

void DockActionTest::blankArea_showsDockGroupOnly()
{
    const DockActionContext context;
    const QStringList expected = {QStringLiteral("AddIcon"), QStringLiteral("DockSettings"),
                                  QStringLiteral("HideDock"), QStringLiteral("LaunchPad"),
                                  QStringLiteral("Quit")};
    QCOMPARE(actionNames(context), expected);
}

void DockActionTest::appItem_showsFullIconGroup()
{
    const DockItem item = makeItem(ItemClass::App);
    DockActionContext context;
    context.item = &item;

    const QStringList expected = {QStringLiteral("Open"),         QStringLiteral("AddIcon"),
                                  QStringLiteral("DeleteIcon"),   QStringLiteral("IconSettings"),
                                  QStringLiteral("DockSettings"), QStringLiteral("HideDock"),
                                  QStringLiteral("LaunchPad"),    QStringLiteral("Quit")};
    QCOMPARE(actionNames(context), expected);
}

void DockActionTest::emptyFolder_hidesOpenAndRemoveChild()
{
    const DockItem item = makeItem(ItemClass::Folder, QString());
    DockActionContext context;
    context.item = &item;

    const QStringList names = actionNames(context);
    QVERIFY(!names.contains(QStringLiteral("Open")));
    QVERIFY(!names.contains(QStringLiteral("RemoveChildItem")));
    QVERIFY(names.contains(QStringLiteral("DeleteIcon")));
    QVERIFY(names.contains(QStringLiteral("AddChildItem")));
}

void DockActionTest::folderWithChildren_showsRemoveChild()
{
    const DockItem item = makeItem(ItemClass::Folder, QStringLiteral("C:/Tools"), 2);
    DockActionContext context;
    context.item = &item;

    const QStringList names = actionNames(context);
    QVERIFY(names.contains(QStringLiteral("Open")));
    QVERIFY(names.contains(QStringLiteral("RemoveChildItem")));
    QVERIFY(isDockActionVisible(DockActionId::RemoveChildItem, context));
}

void DockActionTest::recycleBin_visibilityAndEnabled()
{
    const DockItem item = makeItem(ItemClass::Recycle, QStringLiteral("shell:RecycleBinFolder"));
    DockActionContext context;
    context.item = &item;

    QVERIFY(isDockActionVisible(DockActionId::EmptyRecycleBin, context));
    // 状态已知且为空：置灰
    context.recycleBinKnown = true;
    context.recycleBinFull = false;
    QVERIFY(!isDockActionEnabled(DockActionId::EmptyRecycleBin, context));
    // 状态已知且非空：可点
    context.recycleBinFull = true;
    QVERIFY(isDockActionEnabled(DockActionId::EmptyRecycleBin, context));
    // 状态未知：交给系统判断，保持可点
    context.recycleBinKnown = false;
    QVERIFY(isDockActionEnabled(DockActionId::EmptyRecycleBin, context));
}

void DockActionTest::singletons_hideIconSettings()
{
    for (const ItemClass itemClass :
         {ItemClass::Power, ItemClass::Launchpad, ItemClass::Recycle, ItemClass::StartMenu})
    {
        const DockItem item = makeItem(itemClass, QStringLiteral("shell:MyComputerFolder"));
        DockActionContext context;
        context.item = &item;
        QVERIFY2(!isDockActionVisible(DockActionId::IconSettings, context),
                 qPrintable(dockActionName(DockActionId::IconSettings)));
        QVERIFY2(isDockActionVisible(DockActionId::DeleteIcon, context), "所有条目都应可删");
    }
}

void DockActionTest::everyActionHasName()
{
    for (qint32 value = 0; value < static_cast<qint32>(DockActionId::Count); ++value)
    {
        const auto id = static_cast<DockActionId>(value);
        QVERIFY2(dockActionName(id) != QStringLiteral("Unknown"),
                 qPrintable(QStringLiteral("动作 %1 缺名字").arg(value)));
    }
}

QTEST_MAIN(DockActionTest)

#include "tst_dockaction.moc"
