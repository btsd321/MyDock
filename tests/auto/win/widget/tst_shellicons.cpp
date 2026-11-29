/**
 * @file   tst_shellicons.cpp
 * @brief  ShellIcons 测试：图标数量、单项提取、批量提取与无叠加图标取图。
 *
 * @details
 * 图标源一律用系统自带文件（`%SystemRoot%\System32\notepad.exe`，缺失时依次退到
 * `shell32.dll` / `imageres.dll`），不依赖测试机上有某个第三方 exe；找不到任何可用图标源时
 * `QSKIP` 而不是判过——没验证到就是没验证到。
 *
 * 断言的语义与实现绑定，改实现时这些用例必须一起改：
 * - `shellIconCount()` 对真实图标源返回 `> 0`；空路径、目录、不存在的路径返回 0；
 * - `shellIconAt(path, 0)` 非空；负索引与极大索引返回空 QIcon（负索引在 `ExtractIconExW` 里
 *   是资源 ID 语义，实现先挡掉，不会「悄悄取到 1 号资源」）；
 * - `shellIcons(path, limit)` **只收提取成功的图标**（失败索引跳过），因此长度
 *   `<= min(count, limit)`、每一项都非空；`limit <= 0` 返回空列表，超过
 *   `kShellIconBatchLimit` 时夹到该值；
 * - `shellIconWithoutOverlays()` 对 exe 返回 ≥ 32px 的位图；对 `.lnk` 返回目标图标，
 *   尺寸与直接取目标 exe 一致（不叠加箭头）。
 *
 * 「不带箭头」无法在无头测试里做像素级断言：箭头是 shell 合成出来的覆盖图，测试能稳定验证的是
 * 「快捷方式取到的图标与目标 exe 尺寸一致」。真机验证：在 dock / 启动台添加一个桌面快捷方式，
 * 观察图标右下角是否还有小箭头。
 *
 * @note QIcon / QPixmap 需要 QGuiApplication，所以用 QTEST_MAIN；本用例不创建窗口，
 *       普通 ctest 直接跑，不需要沙盒。
 */
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <algorithm>

#include <QtTest/QtTest>

#include "TestShortcut.hpp"
#include "win/shell/IconLoader.hpp"
#include "win/shell/ShellIcons.hpp"
#include "win/shell/Shortcut.hpp"

namespace
{
/**
 * @brief 找一个本机一定存在的系统图标源。
 * @return 可提取出至少一个图标的系统文件路径；找不到时返回空串。
 * @note `SystemRoot` 为空（极简环境）或候选文件都不带图标时返回空串，由调用方 QSKIP。
 */
QString systemIconSource()
{
    const QString root = qEnvironmentVariable("SystemRoot");
    if (root.isEmpty())
    {
        return {};
    }
    const QStringList candidates{QStringLiteral("notepad.exe"), QStringLiteral("shell32.dll"),
                                 QStringLiteral("imageres.dll")};
    for (const QString& name : candidates)
    {
        const QString path = QDir(root).filePath(QStringLiteral("System32/") + name);
        // 用被测函数本身筛选：存在但没有图标的占位 exe 不能当图标源
        if (QFileInfo(path).isFile() && my_dock::win::shellIconCount(path) > 0)
        {
            return path;
        }
    }
    return {};
}
}  // namespace

/**
 * @brief ShellIcons 测试夹具。
 */
class ShellIconsTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 系统可执行文件 / 库的图标数量应为正数。
     */
    void count_systemIconSource_positive();

    /**
     * @brief 空路径、目录、不存在的路径都返回 0（不拿 shell 的兜底图标充数）。
     */
    void count_invalidPaths_zero();

    /**
     * @brief 第 0 个图标应能提取出来。
     */
    void at_firstIcon_available();

    /**
     * @brief 有多个图标时第 1 个也应能提取（验证索引不是只支持 0）。
     */
    void at_secondIcon_availableWhenPresent();

    /**
     * @brief 有多个图标时，索引 0 与 1 取到的位图应当不同（证明索引真的在前进）。
     */
    void at_indexes_resolveDifferentIcons();

    /**
     * @brief 负索引与极大索引返回空，不崩溃。
     */
    void at_invalidIndexes_empty();

    /**
     * @brief 批量提取返回非空图标，数量不超过 limit。
     */
    void batch_respectsLimit();

    /**
     * @brief limit <= 0 返回空；故意给过大值时会夹到 kShellIconBatchLimit。
     */
    void batch_rejectsNonPositiveAndClamps();

    /**
     * @brief 无叠加取图：系统 exe 返回非空且至少 32px 的位图。
     */
    void withoutOverlays_systemExe_returnsLargePixmap();

    /**
     * @brief 无叠加取图：.lnk 返回目标图标，尺寸与直接取目标 exe 一致。
     */
    void withoutOverlays_shortcut_matchesTargetExtent();
};

void ShellIconsTest::count_systemIconSource_positive()
{
    const QString source = systemIconSource();
    if (source.isEmpty())
    {
        QSKIP("本机找不到可用的系统图标源");
    }
    QVERIFY2(my_dock::win::shellIconCount(source) > 0, qPrintable(source));
}

void ShellIconsTest::count_invalidPaths_zero()
{
    QCOMPARE(my_dock::win::shellIconCount(QString()), 0);
    // 目录不是图标源：ExtractIconExW 对它返回 0
    QCOMPARE(my_dock::win::shellIconCount(qEnvironmentVariable("SystemRoot")), 0);
    // 不存在的路径同样只能是 0，且不能抛异常 / 崩溃
    QCOMPARE(my_dock::win::shellIconCount(QStringLiteral("C:/no_such_dir_my_dock/no_such.exe")), 0);
}

void ShellIconsTest::at_firstIcon_available()
{
    const QString source = systemIconSource();
    if (source.isEmpty())
    {
        QSKIP("本机找不到可用的系统图标源");
    }
    const QIcon icon = my_dock::win::shellIconAt(source, 0);
    QVERIFY2(!icon.isNull(), qPrintable(source));
    // 提取到的是真实位图，而不是只有尺寸信息的空壳
    QVERIFY(!icon.availableSizes().isEmpty());
}

void ShellIconsTest::at_secondIcon_availableWhenPresent()
{
    const QString source = systemIconSource();
    if (source.isEmpty())
    {
        QSKIP("本机找不到可用的系统图标源");
    }
    if (my_dock::win::shellIconCount(source) < 2)
    {
        QSKIP("本机图标源只有一个图标");
    }
    QVERIFY2(!my_dock::win::shellIconAt(source, 1).isNull(), qPrintable(source));
}

void ShellIconsTest::at_indexes_resolveDifferentIcons()
{
    const QString source = systemIconSource();
    if (source.isEmpty())
    {
        QSKIP("本机找不到可用的系统图标源");
    }
    if (my_dock::win::shellIconCount(source) < 2)
    {
        QSKIP("本机图标源只有一个图标");
    }
    // 多图标能力的关键：不同索引必须取到不同位图，否则「选一个图标」没有意义。
    // 按 32px 取，和系统的 large 图标尺寸一致，不做无谓的放大。
    constexpr qint32 kProbeExtent = 32;
    const QImage first =
        my_dock::win::shellIconAt(source, 0).pixmap(kProbeExtent, kProbeExtent).toImage();
    const QImage second =
        my_dock::win::shellIconAt(source, 1).pixmap(kProbeExtent, kProbeExtent).toImage();
    QVERIFY2(!first.isNull(), qPrintable(source));
    QVERIFY2(!second.isNull(), qPrintable(source));
    QVERIFY2(first != second, "索引 0 与 1 取到同一张位图，索引没有真正前进");
}

void ShellIconsTest::at_invalidIndexes_empty()
{
    const QString source = systemIconSource();
    if (source.isEmpty())
    {
        QSKIP("本机找不到可用的系统图标源");
    }
    // 负索引在 ExtractIconExW 里是资源 ID 起点，实现必须自己挡掉
    QVERIFY(my_dock::win::shellIconAt(source, -1).isNull());
    QVERIFY(my_dock::win::shellIconAt(source, -100).isNull());
    // 远超真实数量的索引：shell 返回 0 且句柄为空，实现必须转成空 QIcon
    QVERIFY(my_dock::win::shellIconAt(source, 100000).isNull());
    // 不存在的路径：ExtractIconExW 单项调用返回 0xFFFFFFFF，同样只能是空图标
    QVERIFY(my_dock::win::shellIconAt(QStringLiteral("C:/no_such_dir_my_dock/no_such.exe"), 0)
                .isNull());
}

void ShellIconsTest::batch_respectsLimit()
{
    const QString source = systemIconSource();
    if (source.isEmpty())
    {
        QSKIP("本机找不到可用的系统图标源");
    }
    constexpr qsizetype kLimit = 4;
    const qint32 count = my_dock::win::shellIconCount(source);
    const QList<QIcon> icons = my_dock::win::shellIcons(source, kLimit);

    // 实现语义：只收成功项，所以长度不超过 min(count, limit)
    QVERIFY(icons.size() <= std::min<qsizetype>(count, kLimit));
    QVERIFY(!icons.isEmpty());
    for (const QIcon& icon : icons)
    {
        // 失败项被跳过，列表里不允许出现空图标
        QVERIFY(!icon.isNull());
    }
}

void ShellIconsTest::batch_rejectsNonPositiveAndClamps()
{
    const QString source = systemIconSource();
    if (source.isEmpty())
    {
        QSKIP("本机找不到可用的系统图标源");
    }
    QVERIFY(my_dock::win::shellIcons(source, 0).isEmpty());
    QVERIFY(my_dock::win::shellIcons(source, -1).isEmpty());

    // 故意要远超上限：夹到 kShellIconBatchLimit，不能解出上百个位图
    const QList<QIcon> icons =
        my_dock::win::shellIcons(source, my_dock::win::kShellIconBatchLimit + 100);
    QVERIFY(icons.size() <= my_dock::win::kShellIconBatchLimit);
    QVERIFY(icons.size() <= my_dock::win::shellIconCount(source));
    for (const QIcon& icon : icons)
    {
        QVERIFY(!icon.isNull());
    }
}

void ShellIconsTest::withoutOverlays_systemExe_returnsLargePixmap()
{
    const QString root = qEnvironmentVariable("SystemRoot");
    if (root.isEmpty())
    {
        QSKIP("本机没有 SystemRoot，无法定位系统图标源");
    }
    const QString notepad = QDir(root).filePath(QStringLiteral("System32/notepad.exe"));
    if (!QFileInfo(notepad).isFile())
    {
        QSKIP("本机没有 System32\\notepad.exe");
    }

    const QIcon icon = my_dock::win::shellIconWithoutOverlays(notepad);
    QVERIFY2(!icon.isNull(), qPrintable(notepad));
    // 断言源位图尺寸而不是 QIcon::pixmap(64) 的返回尺寸：pixmap() 会把源图缩放/裁到请求尺寸，
    // 用它判断「至少 32px」永远成立。availableSizes() 反映的是真正解码出来的源位图。
    const QList<QSize> sizes = icon.availableSizes();
    QVERIFY2(!sizes.isEmpty(), qPrintable(notepad));
    for (const QSize& size : sizes)
    {
        QVERIFY2(size.width() >= 32 && size.height() >= 32,
                 qPrintable(
                     QStringLiteral("源位图尺寸过小：%1×%2").arg(size.width()).arg(size.height())));
    }
}

void ShellIconsTest::withoutOverlays_shortcut_matchesTargetExtent()
{
    const QString root = qEnvironmentVariable("SystemRoot");
    if (root.isEmpty())
    {
        QSKIP("本机没有 SystemRoot，无法定位系统图标源");
    }
    const QString notepad = QDir(root).filePath(QStringLiteral("System32/notepad.exe"));
    if (!QFileInfo(notepad).isFile())
    {
        QSKIP("本机没有 System32\\notepad.exe");
    }

    // 失败契约：路径必须真实存在，不存在的 .lnk 不能退回通用图标
    QVERIFY(
        my_dock::win::shellIconWithoutOverlays(QStringLiteral("C:/no_such_dir_my_dock/no_such.lnk"))
            .isNull());

    QTemporaryDir tempDir;
    if (!tempDir.isValid())
    {
        QSKIP("无法创建临时目录");
    }
    const QString shortcut = my_dock::test::createShortcut(
        notepad, tempDir.filePath(QStringLiteral("my_dock_target.LNK")));
    if (shortcut.isEmpty())
    {
        // COM 不可用或安全软件拦截创建：跳过而不是判失败，环境问题不能算实现缺陷
        QSKIP("无法创建 .lnk（COM 或安全软件限制）");
    }

    const QIcon shortcutIcon = my_dock::win::shellIconWithoutOverlays(shortcut);
    const QIcon targetIcon = my_dock::win::shellIconWithoutOverlays(notepad);
    QVERIFY2(!shortcutIcon.isNull(), qPrintable(shortcut));
    QVERIFY2(!targetIcon.isNull(), qPrintable(notepad));
    // 比较源位图尺寸（availableSizes）而不是 pixmap(32) 的返回尺寸：后者恒为 32×32，
    // 等于什么都没验证。快捷方式取到的应是目标图标，两条路径的源尺寸必须一致。
    const QList<QSize> shortcutSizes = shortcutIcon.availableSizes();
    const QList<QSize> targetSizes = targetIcon.availableSizes();
    QVERIFY2(!shortcutSizes.isEmpty(), qPrintable(shortcut));
    QVERIFY2(!targetSizes.isEmpty(), qPrintable(notepad));
    QCOMPARE(shortcutSizes, targetSizes);

    // 「修正图标」的索引必须按 iconSourcePath() 解析后的路径解释：ExtractIconExW 不解析
    // 快捷方式，直接对 .lnk 取索引拿不到目标应用的图标
    const QString iconSource = my_dock::win::iconSourcePath(shortcut);
    // canonical 会保留各自的大小写写法，Windows 路径按不区分大小写比较
    QCOMPARE(QString::compare(QFileInfo(iconSource).canonicalFilePath(),
                              QFileInfo(notepad).canonicalFilePath(), Qt::CaseInsensitive),
             0);
    QVERIFY2(!my_dock::win::shellIconAt(iconSource, 0).isNull(), qPrintable(iconSource));

    // IconLoader 集成：dock / 启动台实际走的就是这条路径。比较解码后的图像而不是尺寸：
    // 尺寸恒为 32×32（pixmap 会缩放），图像一致才能证明 .lnk 取到的就是目标图标
    // （叠加快捷方式箭头时像素不同）。基准用 shellIconWithoutOverlays() 的 exe 图标，
    // 不用 IconLoader 的 exe 路径：widget 层跑在 minimal 平台下，QFileIconProvider
    // 给的是通用文件图标，不是真正的 exe 图标。
    const QPixmap expectedTarget = targetIcon.pixmap(QSize(32, 32));
    QVERIFY2(!expectedTarget.isNull(), qPrintable(notepad));
    my_dock::win::IconLoader loader;
    const QPixmap loadedShortcut = loader.pixmap(shortcut, QString(), 32, 1.0);
    QVERIFY2(!loadedShortcut.isNull(), qPrintable(shortcut));
    QCOMPARE(loadedShortcut.toImage(), expectedTarget.toImage());

    // 自定义 iconPath 指向 .lnk 的分支（IconLoader 里与 target 分支并列）：
    // 必须和 target 是 .lnk 一样取到目标图标，而不是带箭头或通用文件图标
    const QPixmap loadedCustom = loader.pixmap(QString(), shortcut, 32, 1.0);
    QVERIFY2(!loadedCustom.isNull(), qPrintable(shortcut));
    QCOMPARE(loadedCustom.toImage(), expectedTarget.toImage());
}

QTEST_MAIN(ShellIconsTest)

#include "tst_shellicons.moc"
