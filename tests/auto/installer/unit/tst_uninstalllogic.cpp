/**
 * @file   tst_uninstalllogic.cpp
 * @brief  installer::UninstallLogic 用例：Run 命令行归属判断、数据目录校验与参数编解码。
 *
 * @details
 * 被测代码编进 MSI 卸载自定义动作 DLL，不依赖 Qt；用例用 Qt Test 驱动，只在边界上把
 * `std::wstring` 转成 `QString` 输出失败信息。全部是纯字符串判断，不访问注册表与磁盘。
 *
 * 覆盖的约束：
 * - Run 值只有指向「本安装目录\my_dock.exe」才算本安装写的（不区分大小写、去引号），
 *   便携版、其他目录、同名前缀目录一律不算；
 * - 用户数据目录只能是 `%LOCALAPPDATA%\my_dock\my_dock`，`..`、根目录、相对路径、
 *   通配符与备用数据流一律拒绝；
 * - 安装目录为根目录或等于 `%LOCALAPPDATA%` 时不允许删除；
 * - CustomActionData 编解码往返一致，格式不对时返回空。
 */
#include <QString>
#include <string>

#include <QtTest/QtTest>

#include "installer/UninstallLogic.hpp"

namespace
{
/// 测试用的 `%LOCALAPPDATA%`。
const wchar_t kLocalAppData[] = L"C:\\Users\\tester\\AppData\\Local";

/// 测试用的默认安装目录。
const wchar_t kInstallDir[] = L"C:\\Users\\tester\\AppData\\Local\\my_dock";

/**
 * @brief 宽字符串转 QString，供 QCOMPARE 输出可读的失败信息。
 * @param text 宽字符串。
 * @return 对应的 QString。
 */
QString toQString(const std::wstring& text)
{
    return QString::fromStdWString(text);
}
}  // namespace

/**
 * @brief UninstallLogic 测试夹具。
 */
class UninstallLogicTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 规范化：分隔符、长路径前缀、末尾反斜杠；盘符根目录保留结尾反斜杠。
     */
    void normalizePath_unifiesSeparatorsAndPrefixes();

    /**
     * @brief 路径比较不区分大小写，空串永远不相同。
     */
    void samePath_ignoresCaseAndRejectsEmpty();

    /**
     * @brief 可信绝对路径：盘符与 UNC 通过，相对路径、`..`、通配符、备用数据流拒绝。
     */
    void isTrustedAbsolutePath_rejectsAmbiguousPaths();

    /**
     * @brief 根目录识别：盘符根、UNC 共享根。
     */
    void isRootPath_detectsRoots();

    /**
     * @brief 从命令行取可执行文件：带引号、不带引号含空格、带参数。
     */
    void executableFromCommand_handlesQuotesAndArguments();

    /**
     * @brief Run 值指向本安装目录时才算本安装写的（去引号、不区分大小写）。
     */
    void commandTargetsInstallDir_matchesOwnExecutable();

    /**
     * @brief 便携版、同名前缀目录、别的 exe、空值都不算本安装写的。
     */
    void commandTargetsInstallDir_rejectsOtherTargets();

    /**
     * @brief 数据目录由 `%LOCALAPPDATA%` 推出，不可信输入返回空串。
     */
    void userDataDirectory_derivesFromLocalAppData();

    /**
     * @brief 删除前的二次校验只接受恰好等于数据目录的路径。
     */
    void isUserDataDirectory_acceptsOnlyExactDirectory();

    /**
     * @brief 安装目录是根目录或 `%LOCALAPPDATA%` 本身时不允许删除。
     */
    void isRemovableInstallDirectory_guardsRoots();

    /**
     * @brief 父键路径。
     */
    void parentKeyPath_stripsLastSegment();

    /**
     * @brief CustomActionData 往返一致，格式不对时返回空。
     */
    void cleanupRequest_roundTripsAndRejectsMalformed();
};

void UninstallLogicTest::normalizePath_unifiesSeparatorsAndPrefixes()
{
    using my_dock::installer::normalizePath;
    QCOMPARE(toQString(normalizePath(L"C:/Users/tester/")), QStringLiteral("C:\\Users\\tester"));
    QCOMPARE(toQString(normalizePath(L"\\\\?\\C:\\Data\\\\")), QStringLiteral("C:\\Data"));
    QCOMPARE(toQString(normalizePath(L"\\\\?\\UNC\\server\\share\\dir")),
             QStringLiteral("\\\\server\\share\\dir"));
    QCOMPARE(toQString(normalizePath(L"C:\\")), QStringLiteral("C:\\"));
    QCOMPARE(toQString(normalizePath(L"  D:\\x  ")), QStringLiteral("D:\\x"));
    QVERIFY(normalizePath(L"").empty());
}

void UninstallLogicTest::samePath_ignoresCaseAndRejectsEmpty()
{
    using my_dock::installer::samePath;
    QVERIFY(samePath(L"C:\\Users\\Tester\\My_Dock", L"c:/users/tester/my_dock/"));
    QVERIFY(samePath(L"\\\\?\\C:\\A\\B", L"C:\\a\\b"));
    QVERIFY(!samePath(L"C:\\A\\B", L"C:\\A\\BC"));
    QVERIFY(!samePath(L"", L""));
    QVERIFY(!samePath(L"C:\\A", L""));
}

void UninstallLogicTest::isTrustedAbsolutePath_rejectsAmbiguousPaths()
{
    using my_dock::installer::isTrustedAbsolutePath;
    QVERIFY(isTrustedAbsolutePath(kInstallDir));
    QVERIFY(isTrustedAbsolutePath(L"C:\\"));
    QVERIFY(isTrustedAbsolutePath(L"\\\\server\\share\\apps\\my_dock"));
    QVERIFY(isTrustedAbsolutePath(L"D:\\Program Files\\my dock"));

    QVERIFY(!isTrustedAbsolutePath(L""));
    QVERIFY(!isTrustedAbsolutePath(L"my_dock"));
    QVERIFY(!isTrustedAbsolutePath(L"\\my_dock"));
    QVERIFY(!isTrustedAbsolutePath(L"C:my_dock"));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\..\\Windows"));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\.\\tester"));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\\\tester"));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\*"));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\a?b"));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\\"tester\""));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\tester:stream"));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\tester."));
    QVERIFY(!isTrustedAbsolutePath(L"C:\\Users\\tester \\x"));
    QVERIFY(!isTrustedAbsolutePath(L"\\\\server"));
    QVERIFY(!isTrustedAbsolutePath(L"\\\\\\share"));
}

void UninstallLogicTest::isRootPath_detectsRoots()
{
    using my_dock::installer::isRootPath;
    QVERIFY(isRootPath(L"C:\\"));
    QVERIFY(isRootPath(L"C:"));
    QVERIFY(isRootPath(L"c:/"));
    QVERIFY(isRootPath(L"\\\\server\\share"));
    QVERIFY(isRootPath(L"\\\\server\\share\\"));
    QVERIFY(isRootPath(L"\\\\server"));
    QVERIFY(!isRootPath(L"C:\\Users"));
    QVERIFY(!isRootPath(L"\\\\server\\share\\dir"));
}

void UninstallLogicTest::executableFromCommand_handlesQuotesAndArguments()
{
    using my_dock::installer::executableFromCommand;
    QCOMPARE(toQString(executableFromCommand(L"\"C:\\Program Files\\my_dock\\my_dock.exe\"")),
             QStringLiteral("C:\\Program Files\\my_dock\\my_dock.exe"));
    QCOMPARE(toQString(executableFromCommand(L"  \"C:\\a b\\my_dock.exe\" --flag")),
             QStringLiteral("C:\\a b\\my_dock.exe"));
    QCOMPARE(toQString(executableFromCommand(L"C:\\a b\\my_dock.exe")),
             QStringLiteral("C:\\a b\\my_dock.exe"));
    QCOMPARE(toQString(executableFromCommand(L"C:\\x\\my_dock.exe --flag")),
             QStringLiteral("C:\\x\\my_dock.exe"));
    QVERIFY(executableFromCommand(L"   ").empty());
}

void UninstallLogicTest::commandTargetsInstallDir_matchesOwnExecutable()
{
    using my_dock::installer::commandTargetsInstallDir;
    QVERIFY(commandTargetsInstallDir(L"\"C:\\Users\\tester\\AppData\\Local\\my_dock\\my_dock.exe\"",
                                     kInstallDir));
    QVERIFY(commandTargetsInstallDir(L"\"c:\\users\\TESTER\\appdata\\local\\MY_DOCK\\MY_DOCK.EXE\"",
                                     kInstallDir));
    QVERIFY(commandTargetsInstallDir(L"C:\\Users\\tester\\AppData\\Local\\my_dock\\my_dock.exe",
                                     L"C:\\Users\\tester\\AppData\\Local\\my_dock\\"));
    QVERIFY(commandTargetsInstallDir(L"\"D:\\Apps\\my dock\\my_dock.exe\"", L"D:/Apps/my dock"));
}

void UninstallLogicTest::commandTargetsInstallDir_rejectsOtherTargets()
{
    using my_dock::installer::commandTargetsInstallDir;
    // 便携版放在别的目录：它的自启动项不归这次卸载管
    QVERIFY(!commandTargetsInstallDir(L"\"D:\\Portable\\my_dock\\my_dock.exe\"", kInstallDir));
    // 同名前缀目录（my_dock2）不能被当成本安装目录
    QVERIFY(!commandTargetsInstallDir(
        L"\"C:\\Users\\tester\\AppData\\Local\\my_dock2\\my_dock.exe\"", kInstallDir));
    // 子目录里的同名 exe 也不算
    QVERIFY(!commandTargetsInstallDir(
        L"\"C:\\Users\\tester\\AppData\\Local\\my_dock\\bin\\my_dock.exe\"", kInstallDir));
    // 同目录的别的程序
    QVERIFY(!commandTargetsInstallDir(
        L"\"C:\\Users\\tester\\AppData\\Local\\my_dock\\my_dock_widgets.exe\"", kInstallDir));
    QVERIFY(!commandTargetsInstallDir(L"", kInstallDir));
    QVERIFY(!commandTargetsInstallDir(L"\"\"", kInstallDir));
    // 安装目录不可信时一律不删
    QVERIFY(!commandTargetsInstallDir(L"\"my_dock.exe\"", L""));
    QVERIFY(!commandTargetsInstallDir(L"\"C:\\x\\..\\my_dock.exe\"", L"C:\\x\\.."));
}

void UninstallLogicTest::userDataDirectory_derivesFromLocalAppData()
{
    using my_dock::installer::userDataDirectory;
    QCOMPARE(toQString(userDataDirectory(kLocalAppData)),
             QStringLiteral("C:\\Users\\tester\\AppData\\Local\\my_dock\\my_dock"));
    QCOMPARE(toQString(userDataDirectory(L"C:/Users/tester/AppData/Local/")),
             QStringLiteral("C:\\Users\\tester\\AppData\\Local\\my_dock\\my_dock"));
    QVERIFY(userDataDirectory(L"").empty());
    QVERIFY(userDataDirectory(L"C:\\").empty());
    QVERIFY(userDataDirectory(L"relative\\Local").empty());
    QVERIFY(userDataDirectory(L"C:\\Users\\..\\Local").empty());
}

void UninstallLogicTest::isUserDataDirectory_acceptsOnlyExactDirectory()
{
    using my_dock::installer::isUserDataDirectory;
    QVERIFY(
        isUserDataDirectory(L"C:\\Users\\tester\\AppData\\Local\\my_dock\\my_dock", kLocalAppData));
    QVERIFY(isUserDataDirectory(L"c:\\users\\tester\\appdata\\local\\MY_DOCK\\my_dock\\",
                                kLocalAppData));

    QVERIFY(!isUserDataDirectory(kLocalAppData, kLocalAppData));
    QVERIFY(!isUserDataDirectory(kInstallDir, kLocalAppData));
    QVERIFY(!isUserDataDirectory(L"C:\\Users\\tester\\AppData\\Local\\my_dock\\my_dock\\..",
                                 kLocalAppData));
    QVERIFY(!isUserDataDirectory(L"C:\\Users\\tester\\AppData\\Local\\my_dock\\my_dock\\x",
                                 kLocalAppData));
    QVERIFY(
        !isUserDataDirectory(L"C:\\Users\\other\\AppData\\Local\\my_dock\\my_dock", kLocalAppData));
    QVERIFY(!isUserDataDirectory(L"C:\\", kLocalAppData));
    QVERIFY(!isUserDataDirectory(L"C:\\my_dock\\my_dock", L"C:\\"));
}

void UninstallLogicTest::isRemovableInstallDirectory_guardsRoots()
{
    using my_dock::installer::isRemovableInstallDirectory;
    QVERIFY(isRemovableInstallDirectory(kInstallDir, kLocalAppData));
    QVERIFY(isRemovableInstallDirectory(L"D:\\Apps\\my_dock", kLocalAppData));

    QVERIFY(!isRemovableInstallDirectory(L"C:\\", kLocalAppData));
    QVERIFY(!isRemovableInstallDirectory(L"\\\\server\\share", kLocalAppData));
    QVERIFY(!isRemovableInstallDirectory(kLocalAppData, kLocalAppData));
    QVERIFY(!isRemovableInstallDirectory(L"C:/Users/tester/AppData/Local/", kLocalAppData));
    QVERIFY(!isRemovableInstallDirectory(L"", kLocalAppData));
    QVERIFY(!isRemovableInstallDirectory(L"my_dock", kLocalAppData));
}

void UninstallLogicTest::parentKeyPath_stripsLastSegment()
{
    using my_dock::installer::parentKeyPath;
    QCOMPARE(toQString(parentKeyPath(L"Software\\btsd321\\my_dock")),
             QStringLiteral("Software\\btsd321"));
    QCOMPARE(toQString(parentKeyPath(L"Software\\btsd321\\my_dock\\")),
             QStringLiteral("Software\\btsd321"));
    QVERIFY(parentKeyPath(L"Software").empty());
    QVERIFY(parentKeyPath(L"").empty());
}

void UninstallLogicTest::cleanupRequest_roundTripsAndRejectsMalformed()
{
    using my_dock::installer::CleanupRequest;
    using my_dock::installer::decodeCleanupRequest;
    using my_dock::installer::encodeCleanupRequest;

    CleanupRequest request;
    request.removeUserData = true;
    request.installDir = L"D:\\Apps\\my dock";
    const std::wstring data = encodeCleanupRequest(request);
    QCOMPARE(toQString(data), QStringLiteral("1|D:\\Apps\\my dock"));
    const std::optional<CleanupRequest> decoded = decodeCleanupRequest(data);
    QVERIFY(decoded.has_value());
    QVERIFY(decoded->removeUserData);
    QCOMPARE(toQString(decoded->installDir), QStringLiteral("D:\\Apps\\my dock"));

    const std::optional<CleanupRequest> keep = decodeCleanupRequest(L"0|");
    QVERIFY(keep.has_value());
    QVERIFY(!keep->removeUserData);
    QVERIFY(keep->installDir.empty());

    QVERIFY(!decodeCleanupRequest(L"").has_value());
    QVERIFY(!decodeCleanupRequest(L"1").has_value());
    QVERIFY(!decodeCleanupRequest(L"2|C:\\x").has_value());
    QVERIFY(!decodeCleanupRequest(L"1C:\\x").has_value());
}

QTEST_GUILESS_MAIN(UninstallLogicTest)
#include "tst_uninstalllogic.moc"
