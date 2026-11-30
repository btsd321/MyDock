/**
 * @file   tst_foldermenu.cpp
 * @brief  FolderMenu 的图标式列表、方向、滚动、离开自动关闭与外部拖入接线。
 *
 * @details
 * 菜单不写 DockModel，只负责显示与把路径交回持有者；因此这里同时覆盖两类行为：
 * - 外部拖入：合成 QDragEnterEvent / QDropEvent，走与生产相同的 UrlDropHandler，
 *   `childPathsDropped` 必须按 Copy 语义转发本地路径；
 * - 展示与交互：没有「返回上级」、只显示图标、上下 dock 竖排 / 左右 dock 横排、
 *   一次最多显示 N 个并可滚轮滚动、光标离开「菜单 + 锚点 + 通道」后自动关闭。
 *
 * @note 自动关闭用测试注入的光标位置驱动，不依赖真实桌面移动鼠标。
 */

#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFile>
#include <QMimeData>
#include <QPoint>
#include <QPointF>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>
#include <QWheelEvent>
#include <QWidget>
#include <utility>

#include <QtTest/QtTest>

#include "ui/common/FolderMenu.hpp"
#include "ui/common/FolderMenuTestApi.hpp"
#include "win/shell/IconLoader.hpp"

using my_dock::ui::FolderMenuTestApi;

/**
 * @brief FolderMenu 用例。
 */
class FolderMenuTest : public QObject
{
    Q_OBJECT

private slots:
    /// 拖入两个本地文件：enter 被接受，松手把两个路径按顺序交回。
    void dropLocalFiles_forwardsPaths();

    /// 只带远程 URL 的拖拽被拒绝，且不发任何路径。
    void dropRemoteUrl_isRejectedSilently();

    /// 不再有「返回上级」：可见条目数等于 children 数，图标格子只有一列/一行。
    void openAt_showsChildrenOnlyWithoutBack();

    /// 上下 dock 竖排、左右 dock 横排，且交叉轴尺寸一致。
    void layout_verticalForTopBottom_horizontalForLeftRight();

    /// 一次最多显示 maxVisible 个；滚轮滚动后可见窗口与命中矩形跟着移动。
    void maxVisible_capsAndScrolls();

    /// 光标离开「菜单 + 锚点 + 通道」后延迟关闭；在保活区域内不关闭。
    void autoClose_afterLeavingKeepAlive();

    /// 离开后重新进入保活区域会取消待关闭。
    void autoClose_reenterCancelsPendingClose();

    /// 拖入文件期间即使光标离开也不自动关闭。
    void autoClose_pausedDuringDrop();

    /// refresh() 必须按新条目数重排；清空后直接收起。
    void refresh_relayoutsOpenMenu();

    /// 未 openAt 时 refresh() 是 no-op：不凭空显示菜单。
    void refresh_beforeOpenIsNoOp();
};

namespace
{
/**
 * @brief 造一组可显示的 App 子项。
 * @param count 条目数。
 * @return 子项列表，target 指向不存在的本地路径（用例不会真的启动）。
 */
QList<my_dock::core::DockChildItem> makeChildren(qint32 count)
{
    QList<my_dock::core::DockChildItem> children;
    for (qint32 i = 0; i < count; ++i)
    {
        my_dock::core::DockChildItem child;
        child.id = QStringLiteral("child-%1").arg(i);
        child.name = QStringLiteral("条目 %1").arg(i);
        child.target = QStringLiteral("C:/__my_dock_missing__/%1.exe").arg(i);
        child.itemClass = my_dock::core::ItemClass::App;
        children.append(child);
    }
    return children;
}

/**
 * @brief 向菜单发一个滚轮事件。
 * @param menu 目标菜单。
 * @param angleDeltaY 滚轮角度增量（正数向上）。
 */
void sendWheel(my_dock::ui::FolderMenu& menu, qint32 angleDeltaY)
{
    const QPointF pos(menu.width() / 2.0, menu.height() / 2.0);
    QWheelEvent event(pos, menu.mapToGlobal(pos.toPoint()), QPoint(), QPoint(0, angleDeltaY),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&menu, &event);
}
}  // namespace

void FolderMenuTest::dropLocalFiles_forwardsPaths()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList paths;
    for (const QString& name : {QStringLiteral("one.txt"), QStringLiteral("two.txt")})
    {
        const QString path = dir.filePath(name);
        QFile file(path);
        QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
        file.write("stub");
        file.close();
        paths.append(path);
    }

    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    QSignalSpy spy(&menu, &my_dock::ui::FolderMenu::childPathsDropped);

    QMimeData mime;
    QList<QUrl> urls;
    for (const QString& path : std::as_const(paths))
    {
        urls.append(QUrl::fromLocalFile(path));
    }
    mime.setUrls(urls);

    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&menu, &enter);
    QVERIFY2(enter.isAccepted(), "the folder menu must accept a local-file drag");

    // 源提议 Move（资源管理器 Shift 拖拽的真实情形）：菜单只能按 Copy 接收
    QDropEvent drop(QPointF(6, 7), Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                    Qt::ShiftModifier);
    QCOMPARE(drop.proposedAction(), Qt::MoveAction);
    QCoreApplication::sendEvent(&menu, &drop);
    QVERIFY(drop.isAccepted());
    QCOMPARE(drop.dropAction(), Qt::CopyAction);
    // 信号是排队发射的（拖放回调里同步发会与 handler 析构撞车），等事件循环送到
    QTRY_COMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toStringList(), paths);
}

void FolderMenuTest::dropRemoteUrl_isRejectedSilently()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    QSignalSpy spy(&menu, &my_dock::ui::FolderMenu::childPathsDropped);

    QMimeData mime;
    mime.setUrls({QUrl(QStringLiteral("https://example.com/a"))});
    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&menu, &enter);
    QVERIFY(!enter.isAccepted());
    QCOMPARE(spy.count(), 0);
}

void FolderMenuTest::openAt_showsChildrenOnlyWithoutBack()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    menu.openAt(makeChildren(2), QRect(120, 260, 40, 40), Qt::BottomEdge);
    QVERIFY2(menu.isVisible(), "openAt must show a non-empty menu");

    // 只有两个 children：可见数就是 2，没有额外的「返回上级」占位
    QCOMPARE(FolderMenuTestApi::visibleCount(menu), qsizetype(2));
    QVERIFY2(!FolderMenuTestApi::entryRect(menu, 0).isEmpty(), "the first child must be visible");
    QVERIFY2(!FolderMenuTestApi::entryRect(menu, 1).isEmpty(), "the second child must be visible");
    QVERIFY2(FolderMenuTestApi::entryRect(menu, 2).isEmpty(), "there must be no extra Back entry");

    // 竖排：宽只有一个图标格 + 内边距；高 = 2 格 + 内边距
    QCOMPARE(menu.width(), qint32(44 + 6 * 2));
    QCOMPARE(menu.height(), qint32(44 * 2 + 6 * 2));
}

void FolderMenuTest::layout_verticalForTopBottom_horizontalForLeftRight()
{
    my_dock::win::IconLoader loader;

    my_dock::ui::FolderMenu bottom(loader, nullptr);
    bottom.openAt(makeChildren(3), QRect(300, 900, 40, 40), Qt::BottomEdge);
    QVERIFY(bottom.isVisible());
    QVERIFY2(bottom.height() > bottom.width(), "bottom dock must list icons vertically");

    my_dock::ui::FolderMenu top(loader, nullptr);
    top.openAt(makeChildren(3), QRect(300, 40, 40, 40), Qt::TopEdge);
    QVERIFY2(top.height() > top.width(), "top dock must list icons vertically");

    my_dock::ui::FolderMenu left(loader, nullptr);
    left.openAt(makeChildren(3), QRect(40, 500, 40, 40), Qt::LeftEdge);
    QVERIFY2(left.width() > left.height(), "left dock must list icons horizontally");

    my_dock::ui::FolderMenu right(loader, nullptr);
    right.openAt(makeChildren(3), QRect(1800, 500, 40, 40), Qt::RightEdge);
    QVERIFY2(right.width() > right.height(), "right dock must list icons horizontally");
}

void FolderMenuTest::maxVisible_capsAndScrolls()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    menu.setMaxVisibleItems(5);
    menu.openAt(makeChildren(8), QRect(400, 900, 40, 40), Qt::BottomEdge);
    QVERIFY(menu.isVisible());

    QCOMPARE(FolderMenuTestApi::visibleCount(menu), qsizetype(5));
    QCOMPARE(menu.height(), qint32(44 * 5 + 6 * 2));
    QVERIFY2(!FolderMenuTestApi::entryRect(menu, 4).isEmpty(), "the 5th child must be visible");
    QVERIFY2(FolderMenuTestApi::entryRect(menu, 5).isEmpty(), "the 6th child must be scrolled out");

    // 滚轮向下：第一个可见条目变成 1，命中矩形整体上移一格
    const QRect firstRect = FolderMenuTestApi::entryRect(menu, 0);
    sendWheel(menu, -120);
    QCOMPARE(FolderMenuTestApi::firstVisible(menu), qsizetype(1));
    QVERIFY(FolderMenuTestApi::entryRect(menu, 0).isEmpty());
    QVERIFY(!FolderMenuTestApi::entryRect(menu, 5).isEmpty());
    QCOMPARE(FolderMenuTestApi::entryRect(menu, 1).top(), firstRect.top());
    QCOMPARE(FolderMenuTestApi::visibleCount(menu), qsizetype(5));

    // 滚回顶部后把可见数改成 3：高度变矮
    sendWheel(menu, 120);
    QCOMPARE(FolderMenuTestApi::firstVisible(menu), qsizetype(0));
    menu.setMaxVisibleItems(3);
    QCOMPARE(FolderMenuTestApi::visibleCount(menu), qsizetype(3));
    QCOMPARE(menu.height(), qint32(44 * 3 + 6 * 2));

    // 滚到非 0 位置后缩短条目集合：firstVisible 必须被夹到新的 maxFirst
    sendWheel(menu, -120);
    sendWheel(menu, -120);
    sendWheel(menu, -120);
    QCOMPARE(FolderMenuTestApi::firstVisible(menu), qsizetype(3));
    menu.refresh(makeChildren(4));
    QCOMPARE(FolderMenuTestApi::firstVisible(menu), qsizetype(1));
    QVERIFY2(FolderMenuTestApi::entryRect(menu, 0).isEmpty(),
             "after clamping the first visible item, out-of-window entries must be empty");

    // 设置值越界时只改设置本身，由 getter 断言夹取结果
    menu.setMaxVisibleItems(0);
    QCOMPARE(FolderMenuTestApi::maxVisibleItems(menu), 1);
    menu.setMaxVisibleItems(99);
    QCOMPARE(FolderMenuTestApi::maxVisibleItems(menu), 20);
}

void FolderMenuTest::autoClose_afterLeavingKeepAlive()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    const QRect anchor(120, 260, 40, 40);
    menu.openAt(makeChildren(2), anchor, Qt::BottomEdge);
    QVERIFY(menu.isVisible());
    FolderMenuTestApi::setAutoCloseDelay(menu, 120);
    QSignalSpy spy(&menu, &my_dock::ui::FolderMenu::closeRequested);

    // 在锚点图标上（菜单刚弹出时光标仍在这里）：不关闭
    FolderMenuTestApi::setPointer(menu, anchor.center());
    QTest::qWait(80);
    QCOMPARE(spy.count(), 0);

    // 进入菜单：不关闭
    FolderMenuTestApi::setPointer(menu, menu.mapToGlobal(menu.rect().center()));
    QTest::qWait(80);
    QCOMPARE(spy.count(), 0);

    // 离开到远处：持续超过延迟后关闭
    FolderMenuTestApi::setPointer(menu, QPoint(5, 5));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 2000);
}

void FolderMenuTest::autoClose_reenterCancelsPendingClose()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    const QRect anchor(120, 260, 40, 40);
    menu.openAt(makeChildren(2), anchor, Qt::BottomEdge);
    FolderMenuTestApi::setAutoCloseDelay(menu, 300);
    QSignalSpy spy(&menu, &my_dock::ui::FolderMenu::closeRequested);

    // 离开一小段时间（不足延迟）后回到锚点：待关闭状态必须被取消
    FolderMenuTestApi::setPointer(menu, QPoint(5, 5));
    QTest::qWait(80);
    FolderMenuTestApi::setPointer(menu, anchor.center());
    QTest::qWait(350);
    QCOMPARE(spy.count(), 0);

    // 再离开并保持超过延迟：这次才关闭
    FolderMenuTestApi::setPointer(menu, QPoint(5, 5));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 2000);
}

void FolderMenuTest::autoClose_pausedDuringDrop()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("drop.txt"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("stub");
    file.close();

    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    const QRect anchor(120, 260, 40, 40);
    menu.openAt(makeChildren(2), anchor, Qt::BottomEdge);
    FolderMenuTestApi::setAutoCloseDelay(menu, 80);
    QSignalSpy spy(&menu, &my_dock::ui::FolderMenu::closeRequested);

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(path)});
    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&menu, &enter);
    QVERIFY2(enter.isAccepted(), "the menu must accept the local-file drag used by this case");

    // 拖入期间光标即使离开保活区域也不能关闭
    FolderMenuTestApi::setPointer(menu, QPoint(5, 5));
    QTest::qWait(200);
    QCOMPARE(spy.count(), 0);

    // 拖离后恢复自动关闭
    QDragLeaveEvent leave;
    QCoreApplication::sendEvent(&menu, &leave);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 2000);
}

void FolderMenuTest::refresh_relayoutsOpenMenu()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);

    QList<my_dock::core::DockChildItem> children = makeChildren(2);
    const QRect anchor(120, 260, 40, 40);
    menu.openAt(children, anchor, Qt::BottomEdge);
    QVERIFY2(menu.isVisible(), "openAt must show the menu");

    const qint32 heightWithTwo = menu.height();
    const QPoint positionWithTwo = menu.pos();
    QVERIFY(heightWithTwo > 0);

    // 追加一个子项：高度必须按条目数增长，且仍贴在同一个锚点上方（x 不变、向上长）
    children.append(makeChildren(1).at(0));
    menu.refresh(children);
    QVERIFY2(menu.height() > heightWithTwo, "refresh must grow the menu for the new entry");
    QCOMPARE(menu.pos().x(), positionWithTwo.x());
    QVERIFY2(menu.pos().y() < positionWithTwo.y(), "a taller menu grows upward from the anchor");

    // 子项被清空：没有可显示内容，菜单直接收起，避免留下空白面板
    menu.refresh({});
    QVERIFY2(!menu.isVisible(), "an emptied menu must be dismissed");
}

void FolderMenuTest::refresh_beforeOpenIsNoOp()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    QVERIFY(!menu.isVisible());

    menu.refresh(makeChildren(1));
    QVERIFY2(!menu.isVisible(), "refresh must not show a menu that was never opened");
}

QTEST_MAIN(FolderMenuTest)
#include "tst_foldermenu.moc"
