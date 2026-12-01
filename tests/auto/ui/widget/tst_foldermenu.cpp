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

#include <QAction>
#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFile>
#include <QImage>
#include <QMenu>
#include <QMimeData>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QScopedPointer>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>
#include <QWheelEvent>
#include <QWidget>
#include <algorithm>
#include <utility>

#include <QtTest/QtTest>

#include "ui/common/FolderMenu.hpp"
#include "ui/common/FolderMenuTestApi.hpp"
#include "win/shell/IconLoader.hpp"

using my_dock::ui::FolderMenuTestApi;

namespace
{
/**
 * @brief 按文案在菜单里找动作。
 * @param menu 目标菜单。
 * @param text 动作文案（本项目菜单项都不带助记符）。
 * @return 找到的动作；没有该项返回 nullptr。
 */
QAction* actionByText(QMenu* menu, const QString& text)
{
    const QList<QAction*> actions = menu->actions();
    for (QAction* action : actions)
    {
        if (action->text() == text)
        {
            return action;
        }
    }
    return nullptr;
}
}  // namespace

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

    /// 名称药丸随名称变宽，超过上限后按省略号截断（宽度不再增长）。
    void namePill_widensWithNameAndCapsAtLimit();

    /// 面板不再画底色：角落只剩 alpha = 1 的隐形命中层，名称药丸是实心深色。
    void panel_hasNoBackgroundOnlyInvisibleFloor();

    /// 保活区包含整个 dock：指针停在别的 dock 图标上时菜单不收，离开到桌面才收。
    void keepAlive_coversWholeDock();

    /// 条目右键：图标设置 / 打开文件位置 / 上移 / 下移 / 删除子条目，且各自发对信号。
    void contextMenu_entryActionsEmitSignals();

    /// 空白处右键：只有「添加子条目…」。
    void contextMenu_blankOffersAddChild();

    /// 开合信号：展开发 true、收起发 false，重复收起不再发。
    void stateChanged_followsVisibility();

    /// 子图标与锚点图标同列；名称药丸右对齐、与图标保持固定间距。
    void iconsAlignWithAnchorAndNamesHugIcons();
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

    // 竖排：高 = 2 行 + 内边距；宽度由「名称药丸 + 图标」决定，必然大于纯图标宽度
    QCOMPARE(menu.height(),
             qint32(FolderMenuTestApi::rowHeight() * 2 + FolderMenuTestApi::padding() * 2));
    QVERIFY2(
        menu.width() > qint32(FolderMenuTestApi::iconSize() + FolderMenuTestApi::padding() * 2),
        "名称常驻后每行是 药丸 + 图标");
    QVERIFY2(FolderMenuTestApi::pillWidth(menu, 0) > 0, "条目必须有名称药丸");
}

void FolderMenuTest::layout_verticalForTopBottom_horizontalForLeftRight()
{
    my_dock::win::IconLoader loader;

    // 名称药丸让菜单明显变宽，不能再拿「窗口更高还是更宽」当朝向判据：
    // 直接看相邻条目的相对位置 —— 竖排是上下堆叠，横排是左右排开
    const auto stackedVertically = [](my_dock::ui::FolderMenu& menu)
    {
        const QRect first = FolderMenuTestApi::entryRect(menu, 0);
        const QRect second = FolderMenuTestApi::entryRect(menu, 1);
        return !first.isEmpty() && !second.isEmpty() && second.top() > first.top() &&
               second.left() == first.left();
    };
    const auto laidOutHorizontally = [](my_dock::ui::FolderMenu& menu)
    {
        const QRect first = FolderMenuTestApi::entryRect(menu, 0);
        const QRect second = FolderMenuTestApi::entryRect(menu, 1);
        return !first.isEmpty() && !second.isEmpty() && second.left() > first.left() &&
               second.top() == first.top();
    };

    my_dock::ui::FolderMenu bottom(loader, nullptr);
    bottom.openAt(makeChildren(3), QRect(300, 900, 40, 40), Qt::BottomEdge);
    QVERIFY(bottom.isVisible());
    QVERIFY2(!FolderMenuTestApi::isHorizontal(bottom), "bottom dock must list entries vertically");
    QVERIFY2(stackedVertically(bottom), "bottom dock must stack entries top to bottom");

    my_dock::ui::FolderMenu top(loader, nullptr);
    top.openAt(makeChildren(3), QRect(300, 40, 40, 40), Qt::TopEdge);
    QVERIFY2(!FolderMenuTestApi::isHorizontal(top), "top dock must list entries vertically");
    QVERIFY2(stackedVertically(top), "top dock must stack entries top to bottom");

    // 横排只断言朝向：无头平台屏幕很窄，三条「药丸 + 图标」放不下时会自动减到可见一条，
    // 再拿「第二条在第一条右边」当判据就会因为看不见而失败
    my_dock::ui::FolderMenu left(loader, nullptr);
    left.openAt(makeChildren(3), QRect(40, 500, 40, 40), Qt::LeftEdge);
    QVERIFY2(FolderMenuTestApi::isHorizontal(left), "left dock must list entries horizontally");

    my_dock::ui::FolderMenu right(loader, nullptr);
    right.openAt(makeChildren(3), QRect(1800, 500, 40, 40), Qt::RightEdge);
    QVERIFY2(FolderMenuTestApi::isHorizontal(right), "right dock must list entries horizontally");
}

void FolderMenuTest::maxVisible_capsAndScrolls()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    menu.setMaxVisibleItems(5);
    menu.openAt(makeChildren(8), QRect(400, 900, 40, 40), Qt::BottomEdge);
    QVERIFY(menu.isVisible());

    QCOMPARE(FolderMenuTestApi::visibleCount(menu), qsizetype(5));
    QCOMPARE(menu.height(),
             qint32(FolderMenuTestApi::rowHeight() * 5 + FolderMenuTestApi::padding() * 2));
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
    QCOMPARE(menu.height(),
             qint32(FolderMenuTestApi::rowHeight() * 3 + FolderMenuTestApi::padding() * 2));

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

void FolderMenuTest::namePill_widensWithNameAndCapsAtLimit()
{
    my_dock::win::IconLoader loader;
    const QRect anchor(300, 900, 40, 40);
    const auto oneChildNamed = [](const QString& name)
    {
        QList<my_dock::core::DockChildItem> children = makeChildren(1);
        children[0].name = name;
        return children;
    };

    my_dock::ui::FolderMenu narrow(loader, nullptr);
    narrow.openAt(oneChildNamed(QStringLiteral("A")), anchor, Qt::BottomEdge);
    my_dock::ui::FolderMenu wide(loader, nullptr);
    wide.openAt(oneChildNamed(QStringLiteral("一个很长的中文名称")), anchor, Qt::BottomEdge);
    QVERIFY2(wide.width() > narrow.width(), "名称越长，药丸与菜单都应更宽");
    QVERIFY2(FolderMenuTestApi::pillWidth(wide, 0) > FolderMenuTestApi::pillWidth(narrow, 0),
             "药丸宽度必须跟着名称走");

    // 超过上限后按省略号截断：宽度封顶在「上限 + 左右内边距」，不再继续变宽
    my_dock::ui::FolderMenu huge(loader, nullptr);
    huge.openAt(oneChildNamed(QString(200, QLatin1Char('W'))), anchor, Qt::BottomEdge);
    QCOMPARE(FolderMenuTestApi::pillWidth(huge, 0),
             FolderMenuTestApi::pillMaxTextWidth() + 2 * FolderMenuTestApi::pillPadH());
    QVERIFY2(huge.width() == wide.width() || huge.width() > wide.width(),
             "封顶后的宽度不应小于正常名称");
}

void FolderMenuTest::panel_hasNoBackgroundOnlyInvisibleFloor()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    menu.openAt(makeChildren(2), QRect(300, 900, 40, 40), Qt::BottomEdge);
    QVERIFY(menu.isVisible());

    const QPixmap shot = menu.grab();
    const QImage image = shot.toImage();
    const qreal dpr = shot.devicePixelRatio() > 0.0 ? shot.devicePixelRatio() : 1.0;
    const auto pixelAt = [&image, dpr](const QPoint& logical)
    {
        return image.pixelColor(qRound(logical.x() * dpr), qRound(logical.y() * dpr));
    };

    // 面板四角不再有底色：只剩 alpha = 1 的隐形命中层
    const QColor corner = pixelAt(QPoint(1, 1));
    QVERIFY2(corner.alpha() <= 8, "面板不再画底色，只保留隐形命中层");

    // 名称药丸是实心深色底：药丸左内边距内必须取到不透明深色
    const QRect first = FolderMenuTestApi::entryRect(menu, 0);
    QVERIFY(!first.isEmpty());
    const QRect pillRect = FolderMenuTestApi::pillRect(menu, 0);
    QVERIFY(!pillRect.isEmpty());
    const QColor pill = pixelAt(QPoint(pillRect.left() + 4, pillRect.center().y()));
    QVERIFY2(pill.alpha() > 128, "名称药丸必须是实心底色");
    QVERIFY2(pill.lightness() < 96, "名称药丸用的是深色底 + 白字");
}

void FolderMenuTest::keepAlive_coversWholeDock()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    const QRect dock(0, 1000, 400, 46);
    menu.openAt(makeChildren(2), QRect(200, 950, 40, 40), Qt::BottomEdge, dock);
    FolderMenuTestApi::setAutoCloseDelay(menu, 80);
    QSignalSpy spy(&menu, &my_dock::ui::FolderMenu::closeRequested);

    // 指针停在 dock 的别的图标上（不在菜单里）：选择状态下菜单必须留着
    FolderMenuTestApi::setPointer(menu, dock.topLeft() + QPoint(300, 20));
    QTest::qWait(150);
    QCOMPARE(spy.count(), 0);

    // 离开到桌面远处：照旧按延迟收起
    FolderMenuTestApi::setPointer(menu, QPoint(5, 5));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 2000);
}

void FolderMenuTest::contextMenu_entryActionsEmitSignals()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    menu.openAt(makeChildren(3), QRect(300, 900, 40, 40), Qt::BottomEdge);

    QVERIFY(!FolderMenuTestApi::entryRect(menu, 1).isEmpty());
    const QPoint onSecondRow = FolderMenuTestApi::entryRect(menu, 1).center();
    const QScopedPointer<QMenu> context(FolderMenuTestApi::createContextMenu(menu, onSecondRow));
    QVERIFY(context != nullptr);

    QAction* editAction = actionByText(context.data(), QStringLiteral("图标设置…"));
    QAction* revealAction = actionByText(context.data(), QStringLiteral("打开文件位置"));
    QAction* upAction = actionByText(context.data(), QStringLiteral("上移"));
    QAction* downAction = actionByText(context.data(), QStringLiteral("下移"));
    QAction* removeAction = actionByText(context.data(), QStringLiteral("删除子条目"));
    QVERIFY(editAction != nullptr);
    QVERIFY(revealAction != nullptr);
    QVERIFY(upAction != nullptr);
    QVERIFY(downAction != nullptr);
    QVERIFY(removeAction != nullptr);
    // 用例造的目标是本地绝对路径（虽然不存在）：定位项可用
    QVERIFY2(revealAction->isEnabled(), "本地路径的子项应能「打开文件位置」");
    QVERIFY(upAction->isEnabled());
    QVERIFY(downAction->isEnabled());

    QSignalSpy editSpy(&menu, &my_dock::ui::FolderMenu::childEditRequested);
    QSignalSpy moveSpy(&menu, &my_dock::ui::FolderMenu::childMoveRequested);
    QSignalSpy removeSpy(&menu, &my_dock::ui::FolderMenu::childRemoveRequested);
    editAction->trigger();
    removeAction->trigger();
    upAction->trigger();
    QCOMPARE(editSpy.count(), 1);
    QCOMPARE(editSpy.at(0).at(0).toString(), QStringLiteral("child-1"));
    QCOMPARE(removeSpy.count(), 1);
    QCOMPARE(removeSpy.at(0).at(0).toString(), QStringLiteral("child-1"));
    QCOMPARE(moveSpy.count(), 1);
    QCOMPARE(moveSpy.at(0).at(0).toString(), QStringLiteral("child-1"));
    QCOMPARE(moveSpy.at(0).at(1).toInt(), -1);

    // 第一条没有「上移」：置灰而不是隐藏
    const QScopedPointer<QMenu> onFirstRow(
        FolderMenuTestApi::createContextMenu(menu, FolderMenuTestApi::entryRect(menu, 0).center()));
    QVERIFY(onFirstRow != nullptr);
    QVERIFY(!actionByText(onFirstRow.data(), QStringLiteral("上移"))->isEnabled());
}

void FolderMenuTest::contextMenu_blankOffersAddChild()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    menu.openAt(makeChildren(2), QRect(300, 900, 40, 40), Qt::BottomEdge);

    // 右下角落在内边距里（不进任何条目矩形）：这是「空白处」
    const QScopedPointer<QMenu> context(
        FolderMenuTestApi::createContextMenu(menu, QPoint(menu.width() - 2, menu.height() - 2)));
    QVERIFY(context != nullptr);
    QCOMPARE(context->actions().size(), 1);
    QCOMPARE(context->actions().first()->text(), QStringLiteral("添加子条目…"));

    QSignalSpy addSpy(&menu, &my_dock::ui::FolderMenu::childAddRequested);
    context->actions().first()->trigger();
    QCOMPARE(addSpy.count(), 1);
}

void FolderMenuTest::stateChanged_followsVisibility()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);
    QSignalSpy spy(&menu, &my_dock::ui::FolderMenu::stateChanged);

    const QRect anchor(300, 900, 40, 40);
    menu.openAt(makeChildren(2), anchor, Qt::BottomEdge);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toBool(), true);

    // 收起只发一次：持有者据此退出「选择状态」，重复收起不该反复恢复
    menu.dismiss();
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(1).at(0).toBool(), false);
    menu.dismiss();
    QCOMPARE(spy.count(), 2);

    // 再次打开又被通知一次
    menu.openAt(makeChildren(2), anchor, Qt::BottomEdge);
    QCOMPARE(spy.count(), 3);
    QCOMPARE(spy.at(2).at(0).toBool(), true);
}

void FolderMenuTest::iconsAlignWithAnchorAndNamesHugIcons()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::FolderMenu menu(loader, nullptr);

    // 横排与竖排都断言「药丸右边缘 ↔ 图标左边缘」的固定间距；
    // 竖排额外断言图标列与锚点图标同列。锚点要放在「刚好不被屏幕边缘夹紧」的位置，
    // 否则菜单会让位、同列自然被破坏——这里先量一次宽度再反推锚点，避免依赖固定屏幕尺寸
    QList<my_dock::core::DockChildItem> children = makeChildren(3);
    children[0].name = QStringLiteral("短");
    children[1].name = QStringLiteral("一个长一些的名称");
    children[2].name = QStringLiteral("中");

    menu.openAt(children, QRect(120, 160, 40, 40), Qt::BottomEdge);
    QVERIFY(menu.isVisible());
    const QRect avail =
        menu.screen() != nullptr ? menu.screen()->availableGeometry() : menu.geometry();
    const qint32 halfIcon = FolderMenuTestApi::iconSize() / 2;
    // 不夹紧的锚点中心范围：左边 >= 窗口宽 - 内边距 - 半个图标；右边对称
    const qint32 minCenter = menu.width() - FolderMenuTestApi::padding() - halfIcon;
    const qint32 maxCenter = avail.right() + 1 - FolderMenuTestApi::padding() - halfIcon;
    if (minCenter > maxCenter)
    {
        QSKIP("屏幕太窄：放不下一个不被夹紧的菜单");
    }
    const qint32 center = std::clamp(avail.center().x(), minCenter, maxCenter);
    const QRect anchor(center - 20, avail.bottom() - 80, 40, 40);
    menu.openAt(children, anchor, Qt::BottomEdge);
    QVERIFY(menu.isVisible());

    for (qsizetype i = 0; i < 3; ++i)
    {
        const QRect icon = FolderMenuTestApi::iconRect(menu, i);
        const QRect pill = FolderMenuTestApi::pillRect(menu, i);
        QVERIFY2(!icon.isEmpty(), "每个条目都要有子图标");
        QVERIFY2(!pill.isEmpty(), "每个条目都要有名称药丸");
        // 子图标与 dock 上的锚点图标同列（屏幕坐标的中心对齐）
        QCOMPARE(menu.x() + icon.center().x(), anchor.center().x());
        // 名称在左侧、与图标保持固定间距
        QCOMPARE(icon.left() - pill.right(), FolderMenuTestApi::pillGap());
    }

    // 右对齐：长短名称的药丸右边缘相同，左边缘随名称变长而左移
    const QRect shortPill = FolderMenuTestApi::pillRect(menu, 0);
    const QRect longPill = FolderMenuTestApi::pillRect(menu, 1);
    QCOMPARE(shortPill.right(), longPill.right());
    QVERIFY2(longPill.left() < shortPill.left(), "名称越长药丸越往左伸");

    // 横排（左右 dock）：同样保持固定间距
    my_dock::ui::FolderMenu horizontal(loader, nullptr);
    horizontal.openAt(children, QRect(40, 160, 40, 40), Qt::LeftEdge);
    QVERIFY(horizontal.isVisible());
    for (qsizetype i = 0; i < FolderMenuTestApi::visibleCount(horizontal); ++i)
    {
        const QRect icon = FolderMenuTestApi::iconRect(horizontal, i);
        const QRect pill = FolderMenuTestApi::pillRect(horizontal, i);
        QVERIFY(!icon.isEmpty());
        QVERIFY(!pill.isEmpty());
        QCOMPARE(icon.left() - pill.right(), FolderMenuTestApi::pillGap());
    }
}

QTEST_MAIN(FolderMenuTest)
#include "tst_foldermenu.moc"