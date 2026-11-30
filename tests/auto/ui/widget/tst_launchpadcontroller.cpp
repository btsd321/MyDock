/**
 * @file   tst_launchpadcontroller.cpp
 * @brief  启动台协调者用例：条目落盘、读取失败保护与信号。
 *
 * @details 启动台改成「用户自己维护图标」后，控制器里最容易回归的两点：
 * - 添加条目必须立刻落盘，否则用户加完图标重启就没了；
 * - 配置文件读取失败时 save() 必须跳过，否则会用空集合覆盖用户手改的文件。
 *
 * 需要窗口的用例（open()）单独用 MYDOCK_GUI_TESTS 门控，默认跳过。
 */
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <QtTest/QtTest>

#include "core/DockItem.hpp"
#include "ui/launchpad/LaunchPadController.hpp"
#include "ui/launchpad/LaunchPadControllerTestApi.hpp"
#include "ui/launchpad/LaunchPadWindowTestApi.hpp"

using my_dock::ui::LaunchPadControllerTestApi;
using my_dock::ui::LaunchPadWindowTestApi;
#include "ui/launchpad/LaunchPadWindow.hpp"

namespace
{
/**
 * @brief 读取文件全部内容。
 * @param path 文件路径。
 * @return UTF-8 文本；读不到返回空串。
 */
QString readAll(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

/**
 * @brief 造一个可添加的 dock 条目（target 必须是存在的绝对路径）。
 * @param name 显示名。
 * @return 条目。
 */
my_dock::core::DockItem makeDockItem(const QString& name)
{
    my_dock::core::DockItem item;
    item.id = QStringLiteral("dock-1");
    item.name = name;
    item.itemClass = my_dock::core::ItemClass::App;
    item.target = QDir::toNativeSeparators(QString::fromUtf8(qgetenv("SystemRoot")) +
                                           QStringLiteral("/System32/notepad.exe"));
    return item;
}

/**
 * @brief 在临时目录里造一个占位文件（拖入判定要求路径真实存在）。
 * @param dir 临时目录。
 * @param name 文件名（含扩展名）。
 * @return 文件绝对路径；写不进去时返回空串。
 */
QString writeStubFile(const QTemporaryDir& dir, const QString& name)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return {};
    }
    file.write("stub");
    file.close();
    return path;
}

/**
 * @brief 读落盘文件里某个条目（按显示名）的网格槽位。
 * @param path 配置文件路径。
 * @param name 条目显示名。
 * @return 槽位；找不到返回 -1。
 */
qint32 slotFromFile(const QString& path, const QString& name)
{
    const QJsonObject root = QJsonDocument::fromJson(readAll(path).toUtf8()).object();
    const QJsonArray items = root.value(QStringLiteral("items")).toArray();
    for (const QJsonValue& value : items)
    {
        const QJsonObject object = value.toObject();
        if (object.value(QStringLiteral("name")).toString() == name)
        {
            return object.value(QStringLiteral("order")).toInt(-1);
        }
    }
    return -1;
}

/**
 * @brief 读落盘文件里条目名称的顺序。
 * @param path 配置文件路径。
 * @return 名称列表；读不到或格式不对时返回空列表。
 */
QStringList namesFromFile(const QString& path)
{
    const QJsonObject root = QJsonDocument::fromJson(readAll(path).toUtf8()).object();
    const QJsonArray items = root.value(QStringLiteral("items")).toArray();
    QStringList names;
    for (const QJsonValue& value : items)
    {
        names.append(value.toObject().value(QStringLiteral("name")).toString());
    }
    return names;
}
}  // namespace

/**
 * @brief 启动台协调者用例。
 */
class LaunchPadControllerTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 启用测试模式的配置目录，避免写到用户真实配置。
     */
    void initTestCase();

    /**
     * @brief 添加条目要立刻落盘，并发 entriesChanged。
     */
    void addFromDockItem_persistsAndNotifies();

    /**
     * @brief 配置文件读取失败时，save() 不得覆盖它。
     */
    void save_skipsWhenLoadFailed();

    /**
     * @brief 打开启动台要为每个条目建出窗口（需要 GUI）。
     */
    void open_showsWindowWithItems();

    /**
     * @brief 关闭启动台（Alt+Q 第二次按下）要把窗口藏起来并复位占用状态。
     */
    void close_hidesWindow();

    /**
     * @brief 在真实窗口里把图标拖到另一个格子，模型顺序与落盘都要跟着变。
     */
    /**
     * @brief 绘制帧率在建窗前暂存、建窗时下发，窗口已存在时立即生效。
     */
    void renderFps_reachesWindowBeforeAndAfterCreate();

    /**
     * @brief 打开启动台后拖到另一格：条目顺序变化并写回配置。
     */
    void draggingToAnotherCellReordersAndPersists();

    /**
     * @brief 外部拖入的文件按拖拽顺序追加，并立刻落盘。
     */
    void addFromPaths_appendsAndPersists();

    /**
     * @brief 给了插入下标时新条目要出现在该位置（落盘顺序可直接断言）。
     */
    void addFromPaths_insertsAtRequestedIndex();

    /**
     * @brief addFromPathsAtFirstFreeSlot 填最小空槽位（网格中间留空时也不接到末尾）。
     */
    void addFromPathsAtFirstFreeSlot_fillsSmallestGap();

    /**
     * @brief 同一路径重复拖入（同批或再次拖）只保留一条。
     */
    void addFromPaths_skipsDuplicates();

    /**
     * @brief 不可用路径被跳过；全部不可用时不落盘、不发信号。
     */
    void addFromPaths_skipsUnusablePaths();

    /**
     * @brief 落盘后重新加载，条目与顺序都还在（新条目按载入顺序插入）。
     */
    void addFromPaths_survivesReload();
};

void LaunchPadControllerTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

void LaunchPadControllerTest::addFromDockItem_persistsAndNotifies()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    QSignalSpy spy(&controller, &my_dock::ui::LaunchPadController::entriesChanged);

    controller.addFromDockItem(makeDockItem(QStringLiteral("记事本")));

    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(1));
    QCOMPARE(spy.count(), 1);
    // 落盘内容里必须有这条：用户加完图标重启不能丢
    const QString written = readAll(path);
    QVERIFY2(written.contains(QStringLiteral("记事本")), qPrintable(written));
    QVERIFY2(written.contains(QStringLiteral("notepad.exe")), qPrintable(written));
}

void LaunchPadControllerTest::save_skipsWhenLoadFailed()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));
    const QString broken = QStringLiteral("{ this is not valid json");
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(broken.toUtf8());
    }

    {
        my_dock::ui::LaunchPadController controller;
        LaunchPadControllerTestApi::setItemsFilePath(controller, path);
        // 触发一次「读失败 → 尝试写」的路径：读失败时必须跳过写
        controller.addFromDockItem(makeDockItem(QStringLiteral("记事本")));
        controller.save();
    }

    QCOMPARE(readAll(path), broken);
}

void LaunchPadControllerTest::open_showsWindowWithItems()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    controller.addFromDockItem(makeDockItem(QStringLiteral("记事本")));

    controller.open();
    QTRY_VERIFY(controller.isActive());
}

void LaunchPadControllerTest::close_hidesWindow()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    controller.open();
    QTRY_VERIFY(controller.isActive());

    // Alt+Q 的第二次按下走这里：关闭后 isActive() 必须为假，否则 dock 会一直以为启动台占着屏幕
    controller.close();
    QTRY_VERIFY(!controller.isActive());
}

void LaunchPadControllerTest::renderFps_reachesWindowBeforeAndAfterCreate()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    // 窗口还没建：帧率先存在控制器里，建窗时必须补下发（否则启动台永远停 60 帧）
    controller.setRenderFps(120);
    QCOMPARE(LaunchPadControllerTestApi::animationFrameInterval(controller), qint32{-1});

    controller.open();
    QTRY_VERIFY(controller.isActive());
    QCOMPARE(LaunchPadControllerTestApi::animationFrameInterval(controller), qint32{8});

    // 窗口已存在：立即生效，不需要重开启动台
    controller.setRenderFps(30);
    QCOMPARE(LaunchPadControllerTestApi::animationFrameInterval(controller), qint32{33});
    controller.close();
}

void LaunchPadControllerTest::draggingToAnotherCellReordersAndPersists()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    for (const QString& name : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")})
    {
        // 复用文件里的 makeDockItem()：目标路径只在一处维护
        my_dock::core::DockItem item = makeDockItem(name);
        QVERIFY(controller.addFromDockItem(item));
    }
    controller.open();
    QTRY_VERIFY(controller.isActive());

    my_dock::ui::LaunchPadWindow* window = nullptr;
    for (QWidget* widget : QApplication::topLevelWidgets())
    {
        if (auto* candidate = qobject_cast<my_dock::ui::LaunchPadWindow*>(widget))
        {
            window = candidate;
            break;
        }
    }
    QVERIFY2(window != nullptr, "launchpad window not found");
    // 确认就是本用例的窗口：三个条目，避免把拖动作用到别的残留窗口上
    QCOMPARE(window->itemCount(), static_cast<qsizetype>(3));

    // 几何相关：show() 之后把窗口放大，保证目标格子在可见网格内（无头平台屏幕很小）
    window->resize(1280, 800);
    QTest::qWait(40);
    // 把第一个图标拖到第三个格子上
    QTest::qWait(30);
    const QPoint from = LaunchPadWindowTestApi::cellCenter(*window, 0);
    const QPoint to = LaunchPadWindowTestApi::cellCenter(*window, 2);
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
    QTest::mouseMove(window, from + QPoint(30, 0));
    QTest::mouseMove(window, to);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
    QTest::qWait(30);

    // 结构化断言：解析落盘 JSON，items 数组里的名称顺序必须是 B, C, A
    const QJsonObject root = QJsonDocument::fromJson(readAll(path).toUtf8()).object();
    const QJsonArray items = root.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 3);
    QStringList names;
    for (const QJsonValue& value : items)
    {
        names.append(value.toObject().value(QStringLiteral("name")).toString());
    }
    // 拖到第 3 格 = 与那里的图标互换槽位 → 顺序 C、B、A
    QCOMPARE(names, QStringList({QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("A")}));
}

void LaunchPadControllerTest::addFromPaths_appendsAndPersists()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));
    const QString first = writeStubFile(dir, QStringLiteral("alpha.txt"));
    const QString second = writeStubFile(dir, QStringLiteral("beta.txt"));
    QVERIFY(!first.isEmpty());
    QVERIFY(!second.isEmpty());

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    QSignalSpy spy(&controller, &my_dock::ui::LaunchPadController::entriesChanged);

    QVERIFY(controller.addFromPaths({first, second}));
    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(2));
    QCOMPARE(spy.count(), 1);
    // 展示名取文件主名；顺序保持拖拽里的顺序
    QCOMPARE(namesFromFile(path), QStringList({QStringLiteral("alpha"), QStringLiteral("beta")}));
}

void LaunchPadControllerTest::addFromPaths_insertsAtRequestedIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));
    const QString alpha = writeStubFile(dir, QStringLiteral("alpha.txt"));
    const QString beta = writeStubFile(dir, QStringLiteral("beta.txt"));
    const QString gamma = writeStubFile(dir, QStringLiteral("gamma.txt"));
    const QString delta = writeStubFile(dir, QStringLiteral("delta.txt"));
    const QString epsilon = writeStubFile(dir, QStringLiteral("epsilon.txt"));
    QVERIFY(!alpha.isEmpty() && !beta.isEmpty() && !gamma.isEmpty() && !delta.isEmpty() &&
            !epsilon.isEmpty());

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    QVERIFY(controller.addFromPaths({alpha}));
    QVERIFY(controller.addFromPaths({beta}));
    QVERIFY(controller.addFromPaths({gamma}));
    QCOMPARE(namesFromFile(path), QStringList({QStringLiteral("alpha"), QStringLiteral("beta"),
                                               QStringLiteral("gamma")}));

    // 拖到第 2 格（下标 1）：新条目出现在第 2 个，原第 2、3 个各后移一格
    QVERIFY(controller.addFromPaths({delta}, 1));
    QCOMPARE(namesFromFile(path), QStringList({QStringLiteral("alpha"), QStringLiteral("delta"),
                                               QStringLiteral("beta"), QStringLiteral("gamma")}));
    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(4));

    // 下标等于条目数：追加到末尾
    QVERIFY(controller.addFromPaths({epsilon}, 4));
    QCOMPARE(namesFromFile(path),
             QStringList({QStringLiteral("alpha"), QStringLiteral("delta"), QStringLiteral("beta"),
                          QStringLiteral("gamma"), QStringLiteral("epsilon")}));
    // 越界下标同样夹到末尾，不崩
    const QString zeta = writeStubFile(dir, QStringLiteral("zeta.txt"));
    QVERIFY(!zeta.isEmpty());
    QVERIFY(controller.addFromPaths({zeta}, 99));
    QCOMPARE(namesFromFile(path).last(), QStringLiteral("zeta"));
}

void LaunchPadControllerTest::addFromPathsAtFirstFreeSlot_fillsSmallestGap()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString itemsPath =
        QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));
    const QString alpha = writeStubFile(dir, QStringLiteral("alpha.txt"));
    const QString gamma = writeStubFile(dir, QStringLiteral("gamma.txt"));
    const QString delta = writeStubFile(dir, QStringLiteral("delta.txt"));
    const QString epsilon = writeStubFile(dir, QStringLiteral("epsilon.txt"));
    QVERIFY(!alpha.isEmpty() && !gamma.isEmpty() && !delta.isEmpty() && !epsilon.isEmpty());

    // 先造出「槽位 1 空着」的现状：alpha 在 0、gamma 在 2（用户拖动排序后允许中间留空）
    QJsonArray array;
    const auto appendEntry = [](QJsonArray& target, const QString& id, const QString& name,
                                const QString& path, qint32 order)
    {
        QJsonObject object;
        object.insert(QStringLiteral("id"), id);
        object.insert(QStringLiteral("name"), name);
        object.insert(QStringLiteral("target"), path);
        object.insert(QStringLiteral("order"), order);
        target.append(object);
    };
    appendEntry(array, QStringLiteral("id-alpha"), QStringLiteral("alpha"), alpha, 0);
    appendEntry(array, QStringLiteral("id-gamma"), QStringLiteral("gamma"), gamma, 2);
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("items"), array);
    QFile seed(itemsPath);
    QVERIFY(seed.open(QIODevice::WriteOnly));
    seed.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    seed.close();

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, itemsPath);
    QVERIFY(controller.addFromPathsAtFirstFreeSlot({delta}));

    // 落进槽位 1（不是接在最大槽位 3 之后）：文件按槽位升序，所以夹在 alpha 与 gamma 之间
    QCOMPARE(slotFromFile(itemsPath, QStringLiteral("delta")), 1);
    QCOMPARE(
        namesFromFile(itemsPath),
        QStringList({QStringLiteral("alpha"), QStringLiteral("delta"), QStringLiteral("gamma")}));
    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(3));

    // 下一个仍填最小空位：槽位 3
    QVERIFY(controller.addFromPathsAtFirstFreeSlot({epsilon}));
    QCOMPARE(slotFromFile(itemsPath, QStringLiteral("epsilon")), 3);
    QCOMPARE(namesFromFile(itemsPath).last(), QStringLiteral("epsilon"));

    // 与已有条目重复：不新增、不落盘、返回 false
    QVERIFY(!controller.addFromPathsAtFirstFreeSlot({alpha}));
    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(4));
}

void LaunchPadControllerTest::addFromPaths_skipsDuplicates()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));
    const QString alpha = writeStubFile(dir, QStringLiteral("alpha.txt"));
    const QString beta = writeStubFile(dir, QStringLiteral("beta.txt"));
    QVERIFY(!alpha.isEmpty());
    QVERIFY(!beta.isEmpty());

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    QVERIFY(controller.addFromPaths({alpha}));
    QSignalSpy spy(&controller, &my_dock::ui::LaunchPadController::entriesChanged);

    // 同一个文件再拖一次：跳过，不算一次成功的添加
    QVERIFY(!controller.addFromPaths({alpha}));
    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(1));
    QCOMPARE(spy.count(), 0);

    // 同一批里重复也去重，按首次出现的顺序只留一条
    QVERIFY(controller.addFromPaths({beta, beta}));
    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(2));
    QCOMPARE(namesFromFile(path), QStringList({QStringLiteral("alpha"), QStringLiteral("beta")}));
}

void LaunchPadControllerTest::addFromPaths_skipsUnusablePaths()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));
    const QString alpha = writeStubFile(dir, QStringLiteral("alpha.txt"));
    QVERIFY(!alpha.isEmpty());
    const QString missing = dir.filePath(QStringLiteral("missing.txt"));
    QVERIFY(!QFileInfo::exists(missing));

    my_dock::ui::LaunchPadController controller;
    LaunchPadControllerTestApi::setItemsFilePath(controller, path);
    QSignalSpy spy(&controller, &my_dock::ui::LaunchPadController::entriesChanged);

    // 全部不可用：不建条目、不落盘（否则会用空集合覆盖用户的文件）、不发信号
    QVERIFY(!controller.addFromPaths({missing}));
    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(0));
    QCOMPARE(spy.count(), 0);
    QVERIFY(!QFileInfo::exists(path));

    // 一坏一好：跳过坏的，加入好的
    QVERIFY(controller.addFromPaths({missing, alpha}));
    QCOMPARE(controller.itemCount(), static_cast<qsizetype>(1));
    QCOMPARE(namesFromFile(path), QStringList({QStringLiteral("alpha")}));
}

void LaunchPadControllerTest::addFromPaths_survivesReload()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad-items.json"));
    const QString alpha = writeStubFile(dir, QStringLiteral("alpha.txt"));
    const QString beta = writeStubFile(dir, QStringLiteral("beta.txt"));
    const QString gamma = writeStubFile(dir, QStringLiteral("gamma.txt"));
    const QString delta = writeStubFile(dir, QStringLiteral("delta.txt"));
    QVERIFY(!alpha.isEmpty() && !beta.isEmpty() && !gamma.isEmpty() && !delta.isEmpty());

    {
        my_dock::ui::LaunchPadController controller;
        LaunchPadControllerTestApi::setItemsFilePath(controller, path);
        QVERIFY(controller.addFromPaths({alpha}));
        QVERIFY(controller.addFromPaths({beta}));
        // 插到第 2 格：落盘顺序 alpha、gamma、beta
        QVERIFY(controller.addFromPaths({gamma}, 1));
    }

    my_dock::ui::LaunchPadController reloaded;
    LaunchPadControllerTestApi::setItemsFilePath(reloaded, path);
    // 空列表不会新增条目，但会确保模型已从磁盘加载
    QVERIFY(!reloaded.addFromPaths(QStringList()));
    QCOMPARE(reloaded.itemCount(), static_cast<qsizetype>(3));

    // 再插到最前：顺序证明载入的顺序就是落盘的顺序
    QVERIFY(reloaded.addFromPaths({delta}, 0));
    QCOMPARE(namesFromFile(path), QStringList({QStringLiteral("delta"), QStringLiteral("alpha"),
                                               QStringLiteral("gamma"), QStringLiteral("beta")}));
}

QTEST_MAIN(LaunchPadControllerTest)
#include "tst_launchpadcontroller.moc"
