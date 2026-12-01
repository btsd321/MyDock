/**
 * @file   tst_wallpaperengineprobe.cpp
 * @brief  Wallpaper Engine Win32 探测的单元测试：只断言与本机是否安装 WE 无关的性质。
 *
 * @details
 * - 安装目录：要么为空，要么是存在的目录；
 * - 进程检测与显示器序号：调用不崩，序号非负；
 * - `makeBackdropProbes()`：全部函数对象都已填好，读文件 / 判断文件对临时文件给出正确结果。
 */
#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <optional>

#include "win/system/WallpaperEngineProbe.hpp"

/**
 * @brief WallpaperEngineProbe 测试夹具。
 */
class WallpaperEngineProbeTest : public QObject
{
    Q_OBJECT

private slots:
    void installDir_emptyOrExistingDirectory();
    void running_doesNotCrash();
    void monitorIndex_isNonNegative();
    void probes_allFunctionsFilled();
    void probes_readFileAndIsFile_workOnTempFile();
};

void WallpaperEngineProbeTest::installDir_emptyOrExistingDirectory()
{
    const QString dir = my_dock::win::wallpaperEngineInstallDir();
    QVERIFY2(dir.isEmpty() || QFileInfo(dir).isDir(), qPrintable(dir));
}

void WallpaperEngineProbeTest::running_doesNotCrash()
{
    // 结果取决于本机，只要求两次调用都能返回
    const bool first = my_dock::win::isWallpaperEngineRunning();
    const bool second = my_dock::win::isWallpaperEngineRunning();
    Q_UNUSED(first);
    Q_UNUSED(second);
}

void WallpaperEngineProbeTest::monitorIndex_isNonNegative()
{
    QVERIFY(my_dock::win::monitorIndexAt(QPoint(0, 0)) >= 0);
    // 远离任何显示器的点：取不到时按契约返回 0
    QCOMPARE(my_dock::win::monitorIndexAt(QPoint(-1000000, -1000000)), 0);
    QCOMPARE(my_dock::win::monitorIndexAt(QPoint(1000000, 1000000)), 0);
}

void WallpaperEngineProbeTest::probes_allFunctionsFilled()
{
    const my_dock::wallpaper::BackdropProbes probes = my_dock::win::makeBackdropProbes();
    QVERIFY(static_cast<bool>(probes.wallpaperEngineInstallDir));
    QVERIFY(static_cast<bool>(probes.wallpaperEngineRunning));
    QVERIFY(static_cast<bool>(probes.readFile));
    QVERIFY(static_cast<bool>(probes.isFile));
    QVERIFY(static_cast<bool>(probes.systemWallpaperPath));
    QVERIFY(static_cast<bool>(probes.currentUserName));

    // 系统壁纸：要么没有，要么是存在的文件
    const QString wallpaper = probes.systemWallpaperPath();
    QVERIFY2(wallpaper.isEmpty() || QFileInfo(wallpaper).isFile(), qPrintable(wallpaper));
    QCOMPARE(probes.currentUserName(), qEnvironmentVariable("USERNAME"));
}

void WallpaperEngineProbeTest::probes_readFileAndIsFile_workOnTempFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("project.json"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"type":"video","file":"a.mp4"})");
    }

    const my_dock::wallpaper::BackdropProbes probes = my_dock::win::makeBackdropProbes();
    QVERIFY(probes.isFile(path));
    QVERIFY(!probes.isFile(dir.path()));
    QVERIFY(!probes.isFile(dir.filePath(QStringLiteral("missing.json"))));

    const std::optional<QByteArray> bytes = probes.readFile(path);
    QVERIFY(bytes.has_value());
    QCOMPARE(*bytes, QByteArray(R"({"type":"video","file":"a.mp4"})"));
    QVERIFY(!probes.readFile(dir.filePath(QStringLiteral("missing.json"))).has_value());
}

QTEST_GUILESS_MAIN(WallpaperEngineProbeTest)

#include "tst_wallpaperengineprobe.moc"
