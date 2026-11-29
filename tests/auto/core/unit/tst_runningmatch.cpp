/**
 * @file   tst_runningmatch.cpp
 * @brief  RunningMatch 纯逻辑单测：路径归一化、可切换窗口判定与条目匹配规则。
 *
 * @details
 * 本测试不依赖 Win32、文件系统或进程状态，可在任何机器上稳定运行。
 * 窗口可见性等系统行为在 DockWindow 的沙盒 GUI 用例里覆盖，不在这里重复。
 */
#include <QSet>
#include <QString>

#include <QtTest/QtTest>

#include "core/RunningMatch.hpp"

/**
 * @brief RunningMatch 测试夹具。
 */
class RunningMatchTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 路径键应统一分隔符、折叠大小写、去掉冗余段。
     */
    void processPathKey_normalizesPath();

    /**
     * @brief 长路径前缀（\\?\）应被去掉。
     */
    void processPathKey_stripsLongPathPrefix();

    /**
     * @brief 文件名键应等于末段（含扩展名，大小写折叠）。
     */
    void processNameKey_returnsFilename();

    /**
     * @brief 普通应用窗口（有标题、无特殊样式）应判定为可切换。
     */
    void isSwitchableWindow_normalApp_returnsTrue();

    /**
     * @brief 工具窗口（WS_EX_TOOLWINDOW）不应被视为可切换。
     */
    void isSwitchableWindow_toolWindow_returnsFalse();

    /**
     * @brief WS_EX_APPWINDOW 即使同时是工具窗口也应判定为可切换。
     */
    void isSwitchableWindow_appWindowOverridesToolWindow();

    /**
     * @brief 外壳本身的窗口类（Progman 等）不应被视为可切换。
     */
    void isSwitchableWindow_shellClasses_returnsFalse();

    /**
     * @brief 路径完全匹配时应判定为运行中。
     */
    void isTargetRunning_exactPathMatch_returnsTrue();

    /**
     * @brief 路径不匹配时应判定为未运行。
     */
    void isTargetRunning_noMatch_returnsFalse();

    /**
     * @brief 目标在 SystemRoot 下时应按文件名兜底匹配。
     */
    void isTargetRunning_systemRootFileNameMatch_returnsTrue();

    /**
     * @brief 目标不在 SystemRoot 下时不做文件名兜底。
     */
    void isTargetRunning_outsideSystemRoot_noNameFallback();

    /**
     * @brief 空目标键应判定为未运行。
     */
    void isTargetRunning_emptyKey_returnsFalse();
};

void RunningMatchTest::processPathKey_normalizesPath()
{
    const QString backslash = QStringLiteral("C:\\Windows\\System32\\notepad.exe");
    const QString forward = QStringLiteral("C:/Windows/System32/notepad.exe");
    const QString upper = QStringLiteral("C:/WINDOWS/SYSTEM32/NOTEPAD.EXE");

    const QString key = my_dock::core::processPathKey(backslash);
    QVERIFY(!key.contains(QLatin1Char('\\')));
    QCOMPARE(key, my_dock::core::processPathKey(forward));
    QCOMPARE(key, my_dock::core::processPathKey(upper));
}

void RunningMatchTest::processPathKey_stripsLongPathPrefix()
{
    const QString withPrefix = QStringLiteral("\\\\?\\C:\\Program Files\\MyApp\\myapp.exe");
    const QString withoutPrefix = QStringLiteral("C:/Program Files/MyApp/myapp.exe");

    // 去掉 \\?\ 后，两者应产生相同的键
    QCOMPARE(my_dock::core::processPathKey(withPrefix),
             my_dock::core::processPathKey(withoutPrefix));
}

void RunningMatchTest::processNameKey_returnsFilename()
{
    const QString key =
        my_dock::core::processPathKey(QStringLiteral("C:/Windows/System32/Notepad.exe"));
    QCOMPARE(my_dock::core::processNameKey(key), QStringLiteral("notepad.exe"));
}

void RunningMatchTest::isSwitchableWindow_normalApp_returnsTrue()
{
    my_dock::core::WindowTraits traits;
    traits.visible = true;
    traits.hasTitle = true;
    traits.className = QStringLiteral("SomeAppWindow");
    QVERIFY(my_dock::core::isSwitchableWindow(traits));
}

void RunningMatchTest::isSwitchableWindow_toolWindow_returnsFalse()
{
    my_dock::core::WindowTraits traits;
    traits.visible = true;
    traits.hasTitle = true;
    traits.toolWindow = true;
    traits.className = QStringLiteral("SomeAppWindow");
    QVERIFY(!my_dock::core::isSwitchableWindow(traits));
}

void RunningMatchTest::isSwitchableWindow_appWindowOverridesToolWindow()
{
    my_dock::core::WindowTraits traits;
    traits.visible = true;
    traits.hasTitle = true;
    traits.toolWindow = true;
    traits.appWindow = true;  // 强制进任务栏，优先级高于 toolWindow
    traits.className = QStringLiteral("SomeAppWindow");
    QVERIFY(my_dock::core::isSwitchableWindow(traits));
}

void RunningMatchTest::isSwitchableWindow_shellClasses_returnsFalse()
{
    const QStringList shellClasses = {
        QStringLiteral("Progman"),
        QStringLiteral("WorkerW"),
        QStringLiteral("Shell_TrayWnd"),
        QStringLiteral("Shell_SecondaryTrayWnd"),
    };
    for (const QString& cls : shellClasses)
    {
        my_dock::core::WindowTraits traits;
        traits.visible = true;
        traits.hasTitle = true;
        traits.className = cls;
        QVERIFY2(!my_dock::core::isSwitchableWindow(traits), qPrintable(cls));
    }
}

void RunningMatchTest::isTargetRunning_exactPathMatch_returnsTrue()
{
    const QString targetKey =
        my_dock::core::processPathKey(QStringLiteral("C:/Program Files/MyApp/myapp.exe"));
    const QSet<QString> pathKeys = {targetKey};
    const QSet<QString> nameKeys = {my_dock::core::processNameKey(targetKey)};
    QVERIFY(my_dock::core::isTargetRunning(targetKey, pathKeys, nameKeys, {}));
}

void RunningMatchTest::isTargetRunning_noMatch_returnsFalse()
{
    const QString targetKey =
        my_dock::core::processPathKey(QStringLiteral("C:/Program Files/MyApp/myapp.exe"));
    const QString otherKey =
        my_dock::core::processPathKey(QStringLiteral("C:/Program Files/OtherApp/other.exe"));
    const QSet<QString> pathKeys = {otherKey};
    const QSet<QString> nameKeys = {my_dock::core::processNameKey(otherKey)};
    QVERIFY(!my_dock::core::isTargetRunning(targetKey, pathKeys, nameKeys, {}));
}

void RunningMatchTest::isTargetRunning_systemRootFileNameMatch_returnsTrue()
{
    // Win11 notepad.exe 在 WindowsApps 下运行，完整路径与 System32 对不上
    const QString sysRoot = my_dock::core::processPathKey(QStringLiteral("C:/Windows"));
    const QString targetKey =
        my_dock::core::processPathKey(QStringLiteral("C:/Windows/System32/notepad.exe"));
    const QString actualKey = my_dock::core::processPathKey(
        QStringLiteral("C:/Program Files/WindowsApps/Microsoft.WindowsNotepad_xxx/notepad.exe"));
    const QSet<QString> pathKeys = {actualKey};
    const QSet<QString> nameKeys = {my_dock::core::processNameKey(actualKey)};
    QVERIFY(my_dock::core::isTargetRunning(targetKey, pathKeys, nameKeys, sysRoot));
}

void RunningMatchTest::isTargetRunning_outsideSystemRoot_noNameFallback()
{
    // notepad.exe 不在 C:/Windows 下：即使文件名相同也不应兜底
    const QString sysRoot = my_dock::core::processPathKey(QStringLiteral("C:/Windows"));
    const QString targetKey = my_dock::core::processPathKey(QStringLiteral("C:/Tools/notepad.exe"));
    const QString actualKey = my_dock::core::processPathKey(
        QStringLiteral("C:/Program Files/WindowsApps/Microsoft.WindowsNotepad_xxx/notepad.exe"));
    const QSet<QString> pathKeys = {actualKey};
    const QSet<QString> nameKeys = {my_dock::core::processNameKey(actualKey)};
    QVERIFY(!my_dock::core::isTargetRunning(targetKey, pathKeys, nameKeys, sysRoot));
}

void RunningMatchTest::isTargetRunning_emptyKey_returnsFalse()
{
    const QSet<QString> pathKeys = {QStringLiteral("some/key")};
    QVERIFY(!my_dock::core::isTargetRunning({}, pathKeys, pathKeys, {}));
}

QTEST_GUILESS_MAIN(RunningMatchTest)

#include "tst_runningmatch.moc"
