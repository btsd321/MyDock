/**
 * @file   tst_describedroppedpath.cpp
 * @brief  `win::describeDroppedPath()` 的路径判定用例：目录 / 文件 / .lnk / .url。
 *
 * @details
 * 拖入路径的类别与展示名直接决定 dock 条目类型与列表菜单文案，这里逐类锁定：
 * - 目录 → Directory（目录判断先于扩展名，`Folder.lnk` 这样的目录仍按目录收）；
 * - 普通文件 → File，展示名用 `completeBaseName`（中间的 . 不被截断）；
 * - `.url` → InternetShortcut（target 保留 .url 本体）；
 * - `.lnk` → Shortcut（target 保留 .LNK 本体，展示名取解析后的目标文件名；目标不可解析
 *   时退回快捷方式自己的主名；指向目录时保留目录名里的点）。
 *
 * 失败契约：空指针 / 空路径 / 不存在的路径返回 false，且不写输出参数。
 * 相对路径输入必须转成绝对路径：落盘配置不能依赖进程当前工作目录。
 *
 * @note 快捷方式用例依赖 `IShellLinkW` 能写盘，被安全软件拦下时 QSKIP；本文件不创建窗口，
 *       用 QTEST_MAIN（QPixmap 不参与），普通 ctest 直接跑，不需要沙盒。
 */
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include <QtTest/QtTest>

#include "TestShortcut.hpp"
#include "core/DroppedPath.hpp"
#include "win/shell/Shortcut.hpp"

namespace
{
/**
 * @brief 在当前作用域内切换进程工作目录，析构时恢复。
 *
 * @details 相对路径用例必须真的切换 CWD 才能覆盖 `absoluteFilePath()` 的行为；
 *          用 RAII 保证断言失败提前返回时也会恢复，避免污染同一进程里的后续用例。
 */
class ScopedCurrentDir
{
public:
    /**
     * @brief 切换到指定目录。
     * @param path 目标目录（绝对路径）。
     */
    explicit ScopedCurrentDir(const QString& path)
        : m_previous(QDir::currentPath()), m_changed(QDir::setCurrent(path))
    {
    }

    /**
     * @brief 恢复切换前的工作目录。
     */
    ~ScopedCurrentDir()
    {
        if (m_changed)
        {
            QDir::setCurrent(m_previous);
        }
    }

    ScopedCurrentDir(const ScopedCurrentDir&) = delete;
    ScopedCurrentDir& operator=(const ScopedCurrentDir&) = delete;

    /**
     * @brief 查询切换是否成功。
     * @return 切换成功返回 true。
     */
    bool isValid() const
    {
        return m_changed;
    }

private:
    QString m_previous;     ///< 切换前的工作目录
    bool m_changed{false};  ///< 是否真的切换过（失败时析构不能乱恢复）
};
}  // namespace

/**
 * @brief `describeDroppedPath()` 的测试夹具。
 */
class DescribeDroppedPathTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 目录判 Directory，target 是绝对路径，展示名是目录名。
     */
    void directoryKind();

    /**
     * @brief 普通文件判 File，展示名用 completeBaseName（带点的文件名不被截断）。
     */
    void fileKind();

    /**
     * @brief `.url` 判 InternetShortcut，target 保留 .url 本体。
     */
    void internetShortcutKind();

    /**
     * @brief `.lnk` 判 Shortcut：target 保留 .LNK 本体，展示名取目标文件名。
     */
    void shortcutKind();

    /**
     * @brief 名字以 `.lnk` 结尾的目录仍判 Directory（目录判断先于扩展名）。
     */
    void directoryNamedLikeShortcut();

    /**
     * @brief 无法解析目标的 .lnk 仍返回 true，展示名退回快捷方式自己的主名。
     */
    void unreadableShortcutUsesOwnName();

    /**
     * @brief 指向目录的 .lnk：展示名保留目录名里的点。
     */
    void shortcutToDirectoryKeepsDots();

    /**
     * @brief 相对路径输入被转成绝对路径。
     */
    void convertsRelativeInputToAbsolute();

    /**
     * @brief 空指针 / 空路径 / 不存在的路径返回 false，且不写输出参数。
     */
    void rejectsInvalidInput();
};

void DescribeDroppedPathTest::directoryKind()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    my_dock::core::DroppedPath dropped;
    QVERIFY(my_dock::win::describeDroppedPath(dir.path(), &dropped));
    QCOMPARE(dropped.kind, my_dock::core::DroppedKind::Directory);
    // target 是绝对路径：落盘配置不能依赖进程当前工作目录
    QCOMPARE(dropped.target, QDir::cleanPath(QFileInfo(dir.path()).absoluteFilePath()));
    // 展示名取目录名，而不是整条路径
    QCOMPARE(dropped.displayName, QFileInfo(dir.path()).fileName());
}

void DescribeDroppedPathTest::fileKind()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = dir.filePath(QStringLiteral("report.final.pdf"));
    {
        QFile file(filePath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("stub");
    }

    my_dock::core::DroppedPath dropped;
    QVERIFY(my_dock::win::describeDroppedPath(filePath, &dropped));
    QCOMPARE(dropped.kind, my_dock::core::DroppedKind::File);
    // completeBaseName：保留中间的 .final，说明没有退化成 fileName 或 baseName（report）
    QCOMPARE(dropped.displayName, QStringLiteral("report.final"));
    QCOMPARE(dropped.target, QDir::cleanPath(QFileInfo(filePath).absoluteFilePath()));
}

void DescribeDroppedPathTest::internetShortcutKind()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString urlPath = dir.filePath(QStringLiteral("站点链接.url"));
    {
        // .url 就是 INI 文件；实现不解析它，内容只用来确认「文件存在」
        QFile file(urlPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[InternetShortcut]\r\nURL=https://example.com/\r\n");
    }

    my_dock::core::DroppedPath dropped;
    QVERIFY(my_dock::win::describeDroppedPath(urlPath, &dropped));
    QCOMPARE(dropped.kind, my_dock::core::DroppedKind::InternetShortcut);
    // target 保留 .url 本体（不是文件里那串 https 地址），打开行为交给 shell
    QCOMPARE(dropped.target, QDir::cleanPath(QFileInfo(urlPath).absoluteFilePath()));
    QCOMPARE(dropped.displayName, QStringLiteral("站点链接"));
}

void DescribeDroppedPathTest::shortcutKind()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString targetPath = dir.filePath(QStringLiteral("Tool.exe"));
    {
        QFile file(targetPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("stub");
    }

    const QString linkPath = my_dock::test::createShortcut(
        targetPath, dir.filePath(QStringLiteral("Tool 快捷方式.LNK")));
    if (linkPath.isEmpty())
    {
        QSKIP("本机无法用 IShellLinkW 创建快捷方式（安全软件拦截或 COM 不可用）");
    }
    QVERIFY(QFileInfo::exists(linkPath));

    my_dock::core::DroppedPath dropped;
    QVERIFY(my_dock::win::describeDroppedPath(linkPath, &dropped));
    QCOMPARE(dropped.kind, my_dock::core::DroppedKind::Shortcut);
    // target 必须是 .LNK 本体：换成 Tool.exe 会丢掉快捷方式里的参数与工作目录
    QCOMPARE(dropped.target, QDir::cleanPath(QFileInfo(linkPath).absoluteFilePath()));
    // 展示名取解析后的目标文件名
    QCOMPARE(dropped.displayName, QStringLiteral("Tool"));
}

void DescribeDroppedPathTest::directoryNamedLikeShortcut()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString directoryPath = dir.filePath(QStringLiteral("Folder.lnk"));
    QVERIFY(QDir().mkdir(directoryPath));

    my_dock::core::DroppedPath dropped;
    QVERIFY(my_dock::win::describeDroppedPath(directoryPath, &dropped));
    // 目录判断先于扩展名：名字像快捷方式的目录仍按目录收下
    QCOMPARE(dropped.kind, my_dock::core::DroppedKind::Directory);
    QCOMPARE(dropped.displayName, QStringLiteral("Folder.lnk"));
}

void DescribeDroppedPathTest::unreadableShortcutUsesOwnName()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // 不是合法快捷方式（IPersistFile::Load 会失败）：仍要能拖入，展示名退回自己主名
    const QString linkPath = dir.filePath(QStringLiteral("Broken.LNK"));
    {
        QFile file(linkPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("not a shell link");
    }

    my_dock::core::DroppedPath dropped;
    QVERIFY(my_dock::win::describeDroppedPath(linkPath, &dropped));
    QCOMPARE(dropped.kind, my_dock::core::DroppedKind::Shortcut);
    QCOMPARE(dropped.target, QDir::cleanPath(QFileInfo(linkPath).absoluteFilePath()));
    QCOMPARE(dropped.displayName, QStringLiteral("Broken"));
}

void DescribeDroppedPathTest::shortcutToDirectoryKeepsDots()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString directoryPath = dir.filePath(QStringLiteral("My.Project"));
    QVERIFY(QDir().mkdir(directoryPath));

    const QString linkPath =
        my_dock::test::createShortcut(directoryPath, dir.filePath(QStringLiteral("项目目录.LNK")));
    if (linkPath.isEmpty() || my_dock::win::resolveShortcutTarget(linkPath).isEmpty())
    {
        QSKIP("本机无法用 IShellLinkW 写入目录目标（安全软件拦截或 COM 不可用）");
    }

    my_dock::core::DroppedPath dropped;
    QVERIFY(my_dock::win::describeDroppedPath(linkPath, &dropped));
    QCOMPARE(dropped.kind, my_dock::core::DroppedKind::Shortcut);
    // 目录名里的点不是扩展名：不能按 completeBaseName 截成 "My"
    QCOMPARE(dropped.displayName, QStringLiteral("My.Project"));
}

void DescribeDroppedPathTest::convertsRelativeInputToAbsolute()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    {
        QFile file(dir.filePath(QStringLiteral("relative.txt")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("stub");
    }

    const ScopedCurrentDir currentDir(dir.path());
    QVERIFY(currentDir.isValid());

    my_dock::core::DroppedPath dropped;
    QVERIFY(my_dock::win::describeDroppedPath(QStringLiteral("relative.txt"), &dropped));
    QCOMPARE(dropped.kind, my_dock::core::DroppedKind::File);
    // 落盘配置不能依赖进程当前工作目录：返回的必须是绝对路径
    QVERIFY(QDir::isAbsolutePath(dropped.target));
    QCOMPARE(QFileInfo(dropped.target).canonicalFilePath(),
             QFileInfo(dir.filePath(QStringLiteral("relative.txt"))).canonicalFilePath());
    QCOMPARE(dropped.displayName, QStringLiteral("relative"));
}

void DescribeDroppedPathTest::rejectsInvalidInput()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    my_dock::core::DroppedPath untouched;
    untouched.target = QStringLiteral("C:/sentinel/target.exe");
    untouched.displayName = QStringLiteral("sentinel");
    untouched.kind = my_dock::core::DroppedKind::Directory;

    const QString missing = dir.filePath(QStringLiteral("no-such-file.exe"));
    QVERIFY(!my_dock::win::describeDroppedPath(missing, &untouched));
    // 失败路径不写输出参数（调用方不会拿到半份结果）
    QCOMPARE(untouched.target, QStringLiteral("C:/sentinel/target.exe"));
    QCOMPARE(untouched.displayName, QStringLiteral("sentinel"));
    QCOMPARE(untouched.kind, my_dock::core::DroppedKind::Directory);

    QVERIFY(!my_dock::win::describeDroppedPath(QString(), &untouched));
    QVERIFY(!my_dock::win::describeDroppedPath(missing, nullptr));
}

QTEST_MAIN(DescribeDroppedPathTest)

#include "tst_describedroppedpath.moc"
