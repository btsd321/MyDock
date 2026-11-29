/**
 * @file   tst_droppedpath.cpp
 * @brief  拖入路径到 dock 条目的映射与去重键单元测试。
 *
 * @details
 * 覆盖三组行为：
 * - 字段映射：三种（含 `.url` 共四种）拖入类别对应的 ItemClass、name / target 原样搬运，
 *   id 由调用方给定（空就是空，不在这里生成）；
 * - 子项映射：`DockChildItem` 没有 children，其余字段与主条目一致；
 * - 去重键：大小写、斜杠方向、`.` / `..` 与尾部分隔符都被归一，而不同路径不能撞键。
 *
 * 用例只构造值类型，不访问文件系统，也不需要 QGuiApplication。
 */
#include <QString>
#include <QtGlobal>

#include <QtTest/QtTest>

#include "core/DroppedPath.hpp"

namespace
{
using my_dock::core::DockChildItem;
using my_dock::core::DockItem;
using my_dock::core::DroppedKind;
using my_dock::core::DroppedPath;
using my_dock::core::ItemClass;

/**
 * @brief 构造一条拖入描述。
 * @param target 原始本地路径。
 * @param displayName 展示名。
 * @param kind 拖入类别。
 * @return 填好三个字段的描述。
 */
DroppedPath makeDropped(const QString& target, const QString& displayName, DroppedKind kind)
{
    DroppedPath dropped;
    dropped.target = target;
    dropped.displayName = displayName;
    dropped.kind = kind;
    return dropped;
}
}  // namespace

/**
 * @brief DroppedPath 字段映射测试夹具。
 */
class DroppedPathTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 普通文件映射成 App，target / displayName 原样保留。
     */
    void makeDockItemFromDropped_mapsFileToApp();

    /**
     * @brief 目录映射成 Folder。
     */
    void makeDockItemFromDropped_mapsDirectoryToFolder();

    /**
     * @brief .lnk 映射成 App，target 保留快捷方式本体（不解析成目标 exe）。
     */
    void makeDockItemFromDropped_mapsShortcutToAppKeepingLnkTarget();

    /**
     * @brief .url 映射成 Url，target 保留 .url 本体。
     */
    void makeDockItemFromDropped_mapsInternetShortcutToUrl();

    /**
     * @brief id 原样使用（含空串），iconPath / note / children 保持空。
     */
    void makeDockItemFromDropped_passesIdAndLeavesOptionalFieldsEmpty();

    /**
     * @brief 子项映射与主条目一致，且 note / iconPath 为空。
     */
    void makeDockChildItemFromDropped_mapsFields();

    /**
     * @brief 大小写与斜杠方向不同的同一路径得到同一个键。
     */
    void droppedTargetKey_normalizesCaseAndSeparators();

    /**
     * @brief `.` / `..` 段与尾部斜杠被清理掉，不产生第二个键。
     */
    void droppedTargetKey_collapsesDotSegmentsAndTrailingSeparator();

    /**
     * @brief 不同路径不能撞键；空串保持空串。
     */
    void droppedTargetKey_keepsDistinctPathsDistinct();

    /**
     * @brief `\\?\` 长路径前缀被剥离，且大小写与非 ASCII 字母都按折叠口径比较。
     */
    void droppedTargetKey_stripsLongPathPrefixAndFoldsCase();
};

void DroppedPathTest::makeDockItemFromDropped_mapsFileToApp()
{
    const DroppedPath dropped =
        makeDropped(QStringLiteral("C:/Apps/Demo.exe"), QStringLiteral("Demo"), DroppedKind::File);

    const DockItem item =
        my_dock::core::makeDockItemFromDropped(dropped, QStringLiteral("a1b2c3d4"));
    QCOMPARE(item.id, QStringLiteral("a1b2c3d4"));
    QCOMPARE(item.name, QStringLiteral("Demo"));
    QCOMPARE(item.target, QStringLiteral("C:/Apps/Demo.exe"));
    QCOMPARE(item.itemClass, ItemClass::App);
}

void DroppedPathTest::makeDockItemFromDropped_mapsDirectoryToFolder()
{
    const DroppedPath dropped = makeDropped(QStringLiteral("C:/Tools/脚本"), QStringLiteral("脚本"),
                                            DroppedKind::Directory);

    const DockItem item =
        my_dock::core::makeDockItemFromDropped(dropped, QStringLiteral("d1d1d1d1"));
    QCOMPARE(item.itemClass, ItemClass::Folder);
    QCOMPARE(item.name, QStringLiteral("脚本"));
    QCOMPARE(item.target, QStringLiteral("C:/Tools/脚本"));
}

void DroppedPathTest::makeDockItemFromDropped_mapsShortcutToAppKeepingLnkTarget()
{
    // 展示名是解析后的目标文件名，但 target 必须是 .lnk 本体：
    // 换成 exe 会丢掉快捷方式里的参数与工作目录
    const DroppedPath dropped = makeDropped(QStringLiteral("C:/Users/me/桌面/编辑器.lnk"),
                                            QStringLiteral("编辑器"), DroppedKind::Shortcut);

    const DockItem item =
        my_dock::core::makeDockItemFromDropped(dropped, QStringLiteral("5h0r7cu7"));
    QCOMPARE(item.itemClass, ItemClass::App);
    QCOMPARE(item.name, QStringLiteral("编辑器"));
    QCOMPARE(item.target, QStringLiteral("C:/Users/me/桌面/编辑器.lnk"));
}

void DroppedPathTest::makeDockItemFromDropped_mapsInternetShortcutToUrl()
{
    const DroppedPath dropped = makeDropped(QStringLiteral("C:/Users/me/桌面/文档.url"),
                                            QStringLiteral("文档"), DroppedKind::InternetShortcut);

    const DockItem item =
        my_dock::core::makeDockItemFromDropped(dropped, QStringLiteral("u1111111"));
    // .url 不是 App：点击时交给 shell 打开链接，条目类型要能表达「这是个网址快捷方式」
    QCOMPARE(item.itemClass, ItemClass::Url);
    // target 保留 .url 本体（不是从文件里读出来的 http 地址），打开行为交给 shell
    QCOMPARE(item.target, QStringLiteral("C:/Users/me/桌面/文档.url"));
    QCOMPARE(item.name, QStringLiteral("文档"));
}

void DroppedPathTest::makeDockItemFromDropped_passesIdAndLeavesOptionalFieldsEmpty()
{
    const DroppedPath dropped = makeDropped(QStringLiteral("C:/Docs/report.pdf"),
                                            QStringLiteral("report"), DroppedKind::File);

    // 空 id 表示「由调用方或模型补全」：这个函数不能自己生成一个
    const DockItem anonymous = my_dock::core::makeDockItemFromDropped(dropped, QString());
    QVERIFY(anonymous.id.isEmpty());
    QVERIFY(anonymous.iconPath.isEmpty());
    QVERIFY(anonymous.note.isEmpty());
    QVERIFY(anonymous.children.isEmpty());

    // 非空 id 必须原样带过去，不能被内部改成新值
    const DockItem named =
        my_dock::core::makeDockItemFromDropped(dropped, QStringLiteral("0123456789abcdef"));
    QCOMPARE(named.id, QStringLiteral("0123456789abcdef"));

    // 空展示名不会被兜底成 target：兜底属于解析层（win::describeDroppedPath）
    const DroppedPath nameless =
        makeDropped(QStringLiteral("C:/Docs/report.pdf"), QString(), DroppedKind::File);
    QVERIFY(my_dock::core::makeDockItemFromDropped(nameless, QStringLiteral("idididid"))
                .name.isEmpty());
}

void DroppedPathTest::makeDockChildItemFromDropped_mapsFields()
{
    const DroppedPath directory =
        makeDropped(QStringLiteral("D:/数据/样本"), QStringLiteral("样本"), DroppedKind::Directory);
    const DockChildItem child =
        my_dock::core::makeDockChildItemFromDropped(directory, QStringLiteral("c0c0c0c0"));
    QCOMPARE(child.id, QStringLiteral("c0c0c0c0"));
    QCOMPARE(child.name, QStringLiteral("样本"));
    QCOMPARE(child.target, QStringLiteral("D:/数据/样本"));
    QCOMPARE(child.itemClass, ItemClass::Folder);
    QVERIFY(child.iconPath.isEmpty());
    QVERIFY(child.note.isEmpty());

    // 同一份映射对普通文件也成立；.url 在子项层同样是 Url
    const DroppedPath url = makeDropped(QStringLiteral("D:/链接.url"), QStringLiteral("链接"),
                                        DroppedKind::InternetShortcut);
    const DockChildItem urlChild =
        my_dock::core::makeDockChildItemFromDropped(url, QStringLiteral("c1c1c1c1"));
    QCOMPARE(urlChild.itemClass, ItemClass::Url);
    QCOMPARE(urlChild.target, QStringLiteral("D:/链接.url"));
    QCOMPARE(urlChild.name, QStringLiteral("链接"));
}

void DroppedPathTest::droppedTargetKey_normalizesCaseAndSeparators()
{
    const QString native = QStringLiteral("C:\\Program Files\\Tool\\App.exe");
    const QString forward = QStringLiteral("C:/Program Files/Tool/App.exe");
    const QString lower = QStringLiteral("c:/program files/tool/app.exe");

    QCOMPARE(my_dock::core::droppedTargetKey(native), my_dock::core::droppedTargetKey(forward));
    QCOMPARE(my_dock::core::droppedTargetKey(forward), my_dock::core::droppedTargetKey(lower));
    // 键本身是归一后的形式：小写 + 正斜杠，便于直接比对
    QCOMPARE(my_dock::core::droppedTargetKey(native), lower);
}

void DroppedPathTest::droppedTargetKey_collapsesDotSegmentsAndTrailingSeparator()
{
    const QString canonical = QStringLiteral("c:/tools/app.exe");
    QCOMPARE(my_dock::core::droppedTargetKey(QStringLiteral("C:/Tools/./app.exe")), canonical);
    QCOMPARE(my_dock::core::droppedTargetKey(QStringLiteral("C:/Tools/../Tools/app.exe")),
             canonical);
    QCOMPARE(my_dock::core::droppedTargetKey(QStringLiteral("C:/Tools/")),
             QStringLiteral("c:/tools"));
    QCOMPARE(my_dock::core::droppedTargetKey(QStringLiteral("C:\\Tools\\")),
             QStringLiteral("c:/tools"));
}

void DroppedPathTest::droppedTargetKey_keepsDistinctPathsDistinct()
{
    // 只归一形式，不做前缀 / 包含匹配：不同程序的两个路径必须给出不同的键
    QVERIFY(my_dock::core::droppedTargetKey(QStringLiteral("C:/Tools/a.exe")) !=
            my_dock::core::droppedTargetKey(QStringLiteral("C:/Tools/b.exe")));
    QVERIFY(my_dock::core::droppedTargetKey(QStringLiteral("C:/Tools")) !=
            my_dock::core::droppedTargetKey(QStringLiteral("C:/Tools/App")));

    // 空 target 不产生伪键
    QVERIFY(my_dock::core::droppedTargetKey(QString()).isEmpty());
}

void DroppedPathTest::droppedTargetKey_stripsLongPathPrefixAndFoldsCase()
{
    // 资源管理器在长路径 / 某些 shell 接口下会给出 \\?\ 形式，去重前必须剥掉前缀
    QCOMPARE(my_dock::core::droppedTargetKey(QStringLiteral("\\\\?\\C:\\Tools\\App.exe")),
             QStringLiteral("c:/tools/app.exe"));
    QCOMPARE(my_dock::core::droppedTargetKey(QStringLiteral("//?/C:/Tools/App.exe")),
             QStringLiteral("c:/tools/app.exe"));

    // 大小写折叠不是「只处理 ASCII」：非 ASCII 字母也要归一（德国 'Ä' 与 'ä'）。
    // 注意 Qt 的 case folding 是逐字符映射，不做 ß → ss 这类展开，
    // 所以这里只断言逐字符可折叠的字符
    QCOMPARE(my_dock::core::droppedTargetKey(QStringLiteral("C:/ÄRGER/Demo.exe")),
             my_dock::core::droppedTargetKey(QStringLiteral("c:/ärger/demo.exe")));
}

QTEST_GUILESS_MAIN(DroppedPathTest)

#include "tst_droppedpath.moc"
