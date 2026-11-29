/**
 * @file   tst_appcenterdialog.cpp
 * @brief  应用中心对话框：内置目录内容与选中条目的导出。
 *
 * @note 用例默认跳过（需要 `MYDOCK_GUI_TESTS=1`）：对话框依赖平台插件。
 */
#include <QPushButton>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QToolButton>
#include <QtTest>

#include "core/DockItem.hpp"
#include "render/SkinLoader.hpp"
#include "ui/dialogs/AppCenterDialog.hpp"

namespace
{
/**
 * @brief 按文字找工具栏按钮。
 * @param dialog 对话框。
 * @param text 按钮文字。
 * @return 找到返回按钮，否则 nullptr。
 */
QToolButton* findButton(QWidget* dialog, const QString& text)
{
    for (QToolButton* button : dialog->findChildren<QToolButton*>())
    {
        if (button->text() == text)
        {
            return button;
        }
    }
    return nullptr;
}

/**
 * @brief 收集某一页上的全部条目按钮文字。
 * @param page 页面控件。
 * @return 排序后的按钮文字；排序让「集合比较」不依赖布局顺序。
 */
QStringList buttonTexts(QWidget* page)
{
    QStringList texts;
    for (QToolButton* button : page->findChildren<QToolButton*>())
    {
        texts.append(button->text());
    }
    texts.sort();
    return texts;
}
}  // namespace

/**
 * @brief 应用中心用例。
 */
class AppCenterDialogTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief GUI 用例门控。
     */
    void initTestCase();

    /**
     * @brief 内置目录包含 8 类小部件与图标应用两类条目。
     */
    void builtinCatalog_hasWidgetsAndNativeEntries();

    /**
     * @brief 小部件应用与图标应用分属两页：小部件不进 dock，图标应用才进。
     */
    void builtinCatalog_splitsWidgetsFromIcons();

    /**
     * @brief 点「时钟」发出 widgetChosen，点「计算器」发出 itemChosen。
     */
    void clickingEntries_routesByCategory();

    /**
     * @brief 「列表菜单」建出来是空 target 的 Folder，且用专属图标而不是文件夹图标。
     */
    void listMenu_usesDedicatedIcon();

    /**
     * @brief 从启动台打开时不能被子窗口盖住：窗口必须带置顶标志。
     */
    void windowFlags_stayOnTop();

    /**
     * @brief 无标题栏面板可以按住空白处拖动（启动台是全屏窗口，不能被挡住还不能挪）。
     */
    void dragging_emptyAreaMovesWindow();
};

void AppCenterDialogTest::initTestCase()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }
}

void AppCenterDialogTest::builtinCatalog_hasWidgetsAndNativeEntries()
{
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::AppCenterDialog dialog(skin, nullptr);

    const QStringList expected = {
        QStringLiteral("时钟"),     QStringLiteral("日历"),   QStringLiteral("系统监控"),
        QStringLiteral("频谱"),     QStringLiteral("电池"),   QStringLiteral("待办"),
        QStringLiteral("便签"),     QStringLiteral("天气"),   QStringLiteral("列表菜单"),
        QStringLiteral("启动台"),   QStringLiteral("电源"),   QStringLiteral("回收站"),
        QStringLiteral("开始菜单"), QStringLiteral("分隔符"), QStringLiteral("计算器"),
        QStringLiteral("截图"),
    };
    for (const QString& name : expected)
    {
        QVERIFY2(findButton(&dialog, name) != nullptr,
                 qPrintable(QStringLiteral("内置目录缺少条目：") + name));
    }
}

void AppCenterDialogTest::builtinCatalog_splitsWidgetsFromIcons()
{
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::AppCenterDialog dialog(skin, nullptr);

    QStackedWidget* pages = dialog.findChild<QStackedWidget*>();
    QVERIFY(pages != nullptr);
    // 页签数必须等于页面数：插入一页却忘了加页签（或反过来）时先在这里失败
    QCOMPARE(pages->count(), 4);

    // 按钮的父对象就是所在页：两页必须在不同页上，否则「选中后在桌面创建」
    // 与「在 dock 新增图标」还会被混在一起
    QToolButton* widgetButton = findButton(&dialog, QStringLiteral("时钟"));
    QToolButton* iconButton = findButton(&dialog, QStringLiteral("列表菜单"));
    QVERIFY(widgetButton != nullptr);
    QVERIFY(iconButton != nullptr);
    // 内置页包了滚动区：按钮的父对象是页内容，页面本身是 QStackedWidget 的直接子对象
    const auto pageHost = [pages](QWidget* widget) -> QWidget*
    {
        while (widget != nullptr && widget->parentWidget() != pages)
        {
            widget = widget->parentWidget();
        }
        return widget;
    };
    QWidget* widgetPage = pageHost(widgetButton);
    QWidget* iconPage = pageHost(iconButton);
    QVERIFY(widgetPage != nullptr);
    QVERIFY(iconPage != nullptr);
    QVERIFY(widgetPage != iconPage);
    // 下标即页签顺序：前两页固定是「小部件应用 / 图标应用」
    QCOMPARE(pages->indexOf(widgetPage), 0);
    QCOMPARE(pages->indexOf(iconPage), 1);

    // 两页条目要「全等」而不是抽查两个：漏分任何一个条目都会被这里抓到
    QStringList expectedWidgets = {
        QStringLiteral("时钟"), QStringLiteral("日历"), QStringLiteral("系统监控"),
        QStringLiteral("频谱"), QStringLiteral("电池"), QStringLiteral("待办"),
        QStringLiteral("便签"), QStringLiteral("天气"),
    };
    QStringList expectedIcons = {
        QStringLiteral("列表菜单"), QStringLiteral("启动台"),   QStringLiteral("电源"),
        QStringLiteral("回收站"),   QStringLiteral("开始菜单"), QStringLiteral("计算机"),
        QStringLiteral("终端"),     QStringLiteral("设置"),     QStringLiteral("任务管理器"),
        QStringLiteral("记事本"),   QStringLiteral("分隔符"),   QStringLiteral("计算器"),
        QStringLiteral("截图"),     QStringLiteral("锁定"),     QStringLiteral("睡眠"),
        QStringLiteral("注销"),     QStringLiteral("重启"),     QStringLiteral("关机"),
    };
    expectedWidgets.sort();
    expectedIcons.sort();

    const QStringList widgetTexts = buttonTexts(widgetPage);
    const QStringList iconTexts = buttonTexts(iconPage);
    QCOMPARE(widgetTexts, expectedWidgets);
    QCOMPARE(iconTexts, expectedIcons);

    // 两页互不含对方条目：差集为空（全等断言已经覆盖，这里显式表达意图）
    QVERIFY(!widgetTexts.contains(QStringLiteral("计算器")));
    QVERIFY(!iconTexts.contains(QStringLiteral("时钟")));
}

void AppCenterDialogTest::clickingEntries_routesByCategory()
{
    qRegisterMetaType<my_dock::core::DockItem>();
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::AppCenterDialog dialog(skin, nullptr);
    QSignalSpy itemSpy(&dialog, &my_dock::ui::AppCenterDialog::itemChosen);
    QSignalSpy widgetSpy(&dialog, &my_dock::ui::AppCenterDialog::widgetChosen);

    // 小部件：只告诉调用方要建哪个小部件，不产生 dock 条目
    QToolButton* widgetButton = findButton(&dialog, QStringLiteral("时钟"));
    QVERIFY(widgetButton != nullptr);
    widgetButton->click();
    QCOMPARE(itemSpy.count(), 0);
    QCOMPARE(widgetSpy.count(), 1);
    QCOMPARE(widgetSpy.at(0).at(0).toString(), QStringLiteral("clock"));

    // 图标应用：仍然作为 dock 条目发出
    QToolButton* appButton = findButton(&dialog, QStringLiteral("计算器"));
    QVERIFY(appButton != nullptr);
    appButton->click();
    QCOMPARE(itemSpy.count(), 1);
    QCOMPARE(widgetSpy.count(), 1);
    const auto app = itemSpy.at(0).at(0).value<my_dock::core::DockItem>();
    QCOMPARE(app.itemClass, my_dock::core::ItemClass::App);
    QVERIFY2(!app.target.isEmpty(), "calculator target must be resolved");
}

void AppCenterDialogTest::listMenu_usesDedicatedIcon()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }
    qRegisterMetaType<my_dock::core::DockItem>();
    my_dock::ui::AppCenterDialog dialog(my_dock::render::SkinLoader::defaultSpec());
    QSignalSpy itemSpy(&dialog, &my_dock::ui::AppCenterDialog::itemChosen);

    QToolButton* listButton = findButton(&dialog, QStringLiteral("列表菜单"));
    QVERIFY(listButton != nullptr);
    listButton->click();
    QCOMPARE(itemSpy.count(), 1);
    const auto item = itemSpy.at(0).at(0).value<my_dock::core::DockItem>();
    QCOMPARE(item.itemClass, my_dock::core::ItemClass::Folder);
    QVERIFY2(item.target.isEmpty(), "列表菜单是空容器，建的时候不该带 target");
    // 不能复用文件夹图标：列表菜单里可以放文件夹 / 网址 / 应用，三种语义都不一样
    QCOMPARE(item.iconPath, QStringLiteral(":/icons/app/list-menu.png"));
}

void AppCenterDialogTest::windowFlags_stayOnTop()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }
    my_dock::ui::AppCenterDialog dialog(my_dock::render::SkinLoader::defaultSpec());
    QVERIFY(dialog.windowFlags().testFlag(Qt::WindowStaysOnTopHint));
}

void AppCenterDialogTest::dragging_emptyAreaMovesWindow()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }
    my_dock::ui::AppCenterDialog dialog(my_dock::render::SkinLoader::defaultSpec());
    dialog.show();
    QTest::qWait(30);

    const QPoint before = dialog.pos();
    // 按在面板角落的空白处（避开侧栏按钮与右侧页面），再移动一段距离
    const QPoint grab(dialog.width() - 8, dialog.height() - 8);
    QTest::mousePress(&dialog, Qt::LeftButton, Qt::NoModifier, grab);
    QTest::mouseMove(&dialog, grab + QPoint(40, 24));
    QTest::mouseRelease(&dialog, Qt::LeftButton, Qt::NoModifier, grab + QPoint(40, 24));

    QCOMPARE(dialog.pos(), before + QPoint(40, 24));
}

QTEST_MAIN(AppCenterDialogTest)
#include "tst_appcenterdialog.moc"
