/**
 * @file   tst_applaunch.cpp
 * @brief  「先激活、再启动」的纯逻辑用例：路径键匹配与目标分类。
 *
 * @details
 * 现场问题：dock 里点 DeepSeek Harness 图标不弹窗 —— 应用已在运行，`QDesktopServices::openUrl`
 * 只是再启动一次，Electron 第二实例转发后自行退出、主窗口不被前置，用户看到「点了没反应」。
 * 修法把顺序改成「先找同路径的已运行窗口并前置，找不到才启动」，本用例覆盖这条判定里
 * 不依赖窗口 API 的部分：
 * - `findWindowForPathKey()`：按快照顺序（Z 序）取第一个命中，键为空/无命中返回 `nullopt`；
 * - `openPathPreferRunning()`：非本地目标返回 `NotLocal`（调用方保持原来的打开方式），
 *   空目标返回 `Failed`。
 *
 * @note 真正的前置与启动是 Win32 调用，只能在真实桌面（手工）验证；这里不驱动窗口。
 */
#include <QString>
#include <QTest>
#include <QtGlobal>
#include <optional>

#include "core/RunningMatch.hpp"
#include "win/input/RunningApps.hpp"
#include "win/shell/AppLaunch.hpp"

using my_dock::core::processPathKey;
using my_dock::win::findWindowForPathKey;
using my_dock::win::OpenPathResult;
using my_dock::win::openPathPreferRunning;
using my_dock::win::RunningSnapshot;
using my_dock::win::RunningWindow;

namespace
{
/**
 * @brief 造一个窗口条目。
 * @param handle 句柄。
 * @param path 进程路径（内部转成路径键）。
 * @return 窗口条目。
 */
RunningWindow makeWindow(quintptr handle, const QString& path)
{
    RunningWindow window;
    window.handle = handle;
    window.pathKey = processPathKey(path);
    window.title = QStringLiteral("title-%1").arg(handle);
    return window;
}
}  // namespace

/**
 * @brief 「先激活、再启动」用例。
 */
class TestAppLaunch : public QObject
{
    Q_OBJECT

private slots:
    void findWindow_emptyKey_returnsNullopt();
    void findWindow_noMatch_returnsNullopt();
    void findWindow_returnsTopmostMatch();
    void findWindow_matchesCaseAndSeparatorInsensitive();
    void openPath_emptyTarget_fails();
    void openPath_nonLocalTarget_isNotLocal();
};

void TestAppLaunch::findWindow_emptyKey_returnsNullopt()
{
    RunningSnapshot snapshot;
    snapshot.windows.append(makeWindow(11, QStringLiteral("C:/Apps/a.exe")));
    QVERIFY(!findWindowForPathKey(snapshot, QString()).has_value());
}

void TestAppLaunch::findWindow_noMatch_returnsNullopt()
{
    RunningSnapshot snapshot;
    snapshot.windows.append(makeWindow(11, QStringLiteral("C:/Apps/a.exe")));
    const QString otherKey = processPathKey(QStringLiteral("C:/Apps/b.exe"));
    QVERIFY(!findWindowForPathKey(snapshot, otherKey).has_value());
}

void TestAppLaunch::findWindow_returnsTopmostMatch()
{
    RunningSnapshot snapshot;
    // 快照按 Z 序自顶向下：第一个命中就是最近用过的窗口
    snapshot.windows.append(makeWindow(21, QStringLiteral("C:/Apps/a.exe")));
    snapshot.windows.append(makeWindow(22, QStringLiteral("C:/Apps/a.exe")));
    const std::optional<quintptr> handle =
        findWindowForPathKey(snapshot, processPathKey(QStringLiteral("C:/Apps/a.exe")));
    QVERIFY(handle.has_value());
    QCOMPARE(*handle, quintptr{21});
}

void TestAppLaunch::findWindow_matchesCaseAndSeparatorInsensitive()
{
    RunningSnapshot snapshot;
    snapshot.windows.append(makeWindow(31, QStringLiteral("C:\\Apps\\DeepSeek Harness.exe")));
    // 条目里存的是正斜杠、且大小写不同：归一后必须命中同一个进程
    const std::optional<quintptr> handle = findWindowForPathKey(
        snapshot, processPathKey(QStringLiteral("c:/apps/deepseek harness.EXE")));
    QVERIFY(handle.has_value());
    QCOMPARE(*handle, quintptr{31});
}

void TestAppLaunch::openPath_emptyTarget_fails()
{
    QString error;
    QCOMPARE(openPathPreferRunning(QString(), &error), OpenPathResult::Failed);
    QVERIFY(!error.isEmpty());
    QCOMPARE(openPathPreferRunning(QStringLiteral("   "), &error), OpenPathResult::Failed);
}

void TestAppLaunch::openPath_nonLocalTarget_isNotLocal()
{
    // shell 命名空间与 URL 都不是本地路径：调用方要继续用 QDesktopServices
    QString error;
    QCOMPARE(openPathPreferRunning(QStringLiteral("shell:MyComputerFolder"), &error),
             OpenPathResult::NotLocal);
    QCOMPARE(openPathPreferRunning(QStringLiteral("ms-settings:"), &error),
             OpenPathResult::NotLocal);
    QCOMPARE(openPathPreferRunning(QStringLiteral("https://example.com"), &error),
             OpenPathResult::NotLocal);
    QVERIFY(error.isEmpty());
}

QTEST_GUILESS_MAIN(TestAppLaunch)

#include "tst_applaunch.moc"
