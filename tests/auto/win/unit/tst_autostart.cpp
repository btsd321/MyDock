/**
 * @file   tst_autostart.cpp
 * @brief  win::AutoStart 用例：Run 注册表项的状态判定与增删。
 *
 * @details
 * 用例**不碰**真正的 `...\CurrentVersion\Run` 键：`AutoStartTarget` 把子键与值名都换成
 * `Software\my_dock_tests\AutoStart` 下的测试值，Windows 不会执行那里的内容。
 * 每个用例前后都删掉值、子键与父键，运行后注册表不残留。
 *
 * 覆盖的是三件容易「看起来对、实际不对」的事：
 * - 值不存在必须报 `Disabled`（不是错误，也不能当成已开启）；
 * - 值指向别的路径必须报 `StalePath`（程序换过目录，上层要重写）；
 * - 值类型不是字符串时必须是 `Error`，不能悄悄当成「没开」。
 */
#include <QCoreApplication>
#include <QDir>
#include <QString>

#include <QtTest/QtTest>

#include "win/system/AutoStart.hpp"

// clang-format off
// windows.h 不能被 clang-format 重排到 Qt 头文件之前
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

#include <string>

namespace
{
/// 测试专用子键：不在 Windows 会执行的自启动路径下。
QString testSubKey()
{
    return QStringLiteral("Software\\my_dock_tests\\AutoStart");
}

/// 测试专用子键的父键，用例结束后一并清理。
QString testParentKey()
{
    return QStringLiteral("Software\\my_dock_tests");
}

/// 测试专用值名。
QString testValueName()
{
    return QStringLiteral("my_dock_test_value");
}

/// 期望写入的命令行（带引号，路径含空格）。
QString commandA()
{
    return QStringLiteral("\"C:\\Program Files\\my_dock\\my_dock.exe\"");
}

/// 另一条命令行，用来构造「指向别的路径」。
QString commandB()
{
    return QStringLiteral("\"D:\\Portable\\my_dock\\my_dock.exe\"");
}

/**
 * @brief 构造指向测试子键的自启动目标。
 * @param command 要写入 / 期望比对命令行；空串表示「由当前 exe 生成」。
 * @return 测试目标。
 */
my_dock::win::AutoStartTarget makeTarget(const QString& command = QString())
{
    my_dock::win::AutoStartTarget target;
    target.subKey = testSubKey();
    target.valueName = testValueName();
    target.command = command;
    return target;
}

/**
 * @brief 删除测试键下的值，忽略「本来就不存在」。
 */
void removeTestValue()
{
    HKEY key = nullptr;
    const std::wstring subKey = testSubKey().toStdWString();
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
    {
        return;
    }
    const std::wstring valueName = testValueName().toStdWString();
    RegDeleteValueW(key, valueName.c_str());
    RegCloseKey(key);
}

/**
 * @brief 删除测试子键与它的父键（只删这两级，不递归）。
 * @note 注册表不提供「删除空键」以外的能力；键里还有别的值时删除会失败，但那是用例
 *       自己没清干净，不该用递归删除掩盖。
 */
void removeTestKeys()
{
    // 先删叶子键再删父键：RegDeleteKey 不递归，父键里还留着子键时删除会失败
    RegDeleteKeyW(HKEY_CURRENT_USER, testSubKey().toStdWString().c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, testParentKey().toStdWString().c_str());
}

/**
 * @brief 在测试键下写一个 REG_DWORD 值，用来构造「类型不是字符串」。
 * @param dwordValue 写入的值。
 * @return 写入成功返回 true。
 */
bool writeDwordValue(DWORD dwordValue)
{
    const std::wstring subKey = testSubKey().toStdWString();
    HKEY key = nullptr;
    DWORD disposition = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, nullptr, &key, &disposition) != ERROR_SUCCESS)
    {
        return false;
    }
    const std::wstring valueName = testValueName().toStdWString();
    const LSTATUS status =
        RegSetValueExW(key, valueName.c_str(), 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&dwordValue), sizeof(dwordValue));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}
}  // namespace

/**
 * @brief AutoStart 测试夹具。
 */
class AutoStartTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 每个用例前清掉可能残留的测试值。
     */
    void init();

    /**
     * @brief 每个用例后清掉测试值、子键与父键，注册表不残留。
     */
    void cleanup();

    /**
     * @brief 生产命令行必须是带引号的当前 exe 路径。
     */
    void command_quotesApplicationPath();

    /**
     * @brief 值不存在时是 Disabled，不是错误。
     */
    void query_missingValueIsDisabled();

    /**
     * @brief 写入后能读回同一条命令行。
     */
    void setEnabled_writesQuotedCommand();

    /**
     * @brief 值指向别的路径时是 StalePath，并把实际命令行带出来。
     */
    void query_differentCommandIsStalePath();

    /**
     * @brief 关闭是幂等的：删掉值以后重复关闭仍然成功。
     */
    void disable_removesValueAndIsIdempotent();

    /**
     * @brief 值类型不是字符串时报 Error，不能当成「没开」。
     */
    void query_nonStringValueIsError();
};

void AutoStartTest::init()
{
    removeTestValue();
}

void AutoStartTest::cleanup()
{
    removeTestValue();
    removeTestKeys();
}

void AutoStartTest::command_quotesApplicationPath()
{
    const QString expected = QStringLiteral("\"") +
                             QDir::toNativeSeparators(QCoreApplication::applicationFilePath()) +
                             QStringLiteral("\"");
    QCOMPARE(my_dock::win::autoStartCommand(), expected);
}

void AutoStartTest::query_missingValueIsDisabled()
{
    QString error = QStringLiteral("stale");
    QString registered = QStringLiteral("stale");
    QCOMPARE(my_dock::win::queryAutoStart(makeTarget(commandA()), &registered, &error),
             my_dock::win::AutoStartState::Disabled);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(registered.isEmpty());
}

void AutoStartTest::setEnabled_writesQuotedCommand()
{
    QString error;
    QVERIFY2(my_dock::win::setAutoStart(true, makeTarget(commandA()), &error), qPrintable(error));

    QString registered;
    QCOMPARE(my_dock::win::queryAutoStart(makeTarget(commandA()), &registered, &error),
             my_dock::win::AutoStartState::Enabled);
    QCOMPARE(registered, commandA());
    QVERIFY2(error.isEmpty(), qPrintable(error));
}

void AutoStartTest::query_differentCommandIsStalePath()
{
    QString error;
    QVERIFY2(my_dock::win::setAutoStart(true, makeTarget(commandA()), &error), qPrintable(error));

    QString registered;
    QCOMPARE(my_dock::win::queryAutoStart(makeTarget(commandB()), &registered, &error),
             my_dock::win::AutoStartState::StalePath);
    // 过期路径要把实际值带出来，上层才能提示「注册表里还是旧路径」
    QCOMPARE(registered, commandA());
}

void AutoStartTest::disable_removesValueAndIsIdempotent()
{
    QString error;
    QVERIFY2(my_dock::win::setAutoStart(true, makeTarget(commandA()), &error), qPrintable(error));
    QVERIFY2(my_dock::win::setAutoStart(false, makeTarget(commandA()), &error), qPrintable(error));
    QCOMPARE(my_dock::win::queryAutoStart(makeTarget(commandA())),
             my_dock::win::AutoStartState::Disabled);

    // 值已经不存在：再关一次仍然成功（幂等）
    QVERIFY2(my_dock::win::setAutoStart(false, makeTarget(commandA()), &error), qPrintable(error));
    QCOMPARE(my_dock::win::queryAutoStart(makeTarget(commandA())),
             my_dock::win::AutoStartState::Disabled);
}

void AutoStartTest::query_nonStringValueIsError()
{
    QVERIFY(writeDwordValue(1));

    QString error;
    QCOMPARE(my_dock::win::queryAutoStart(makeTarget(commandA()), nullptr, &error),
             my_dock::win::AutoStartState::Error);
    QVERIFY2(!error.isEmpty(), "读 REG_DWORD 失败时必须给出原因，不能静默当成未开启");
}

QTEST_GUILESS_MAIN(AutoStartTest)

#include "tst_autostart.moc"
