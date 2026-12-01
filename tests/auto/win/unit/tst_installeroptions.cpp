/**
 * @file   tst_installeroptions.cpp
 * @brief  win::InstallerOptions 用例：安装器一次性自启动值的读取、删除与采纳进 dock 配置。
 *
 * @details
 * 用例**不碰**真实的 `HKCU\Software\btsd321\my_dock`：`InstallerOptionsTarget` 把子键与
 * 值名换成 `Software\my_dock_tests\InstallerOptions` 下的测试值；dock 配置写在
 * `QTemporaryDir` 里。每个用例前后都删掉值、子键与父键，运行后注册表不残留。
 *
 * 覆盖的约束：
 * - 值不存在报 `Absent`，类型不是 DWORD 报 `Invalid`（不能当成「没勾」）；
 * - 采纳成功后配置落盘、注册表值被删除；
 * - 配置读失败时既不采纳也不删值，安装器的选择留到下次。
 */
#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <QtTest/QtTest>

#include "core/DockModel.hpp"
#include "core/DockSettings.hpp"
#include "win/system/InstallerOptions.hpp"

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
/// 测试专用子键：与真实应用子键无关。
QString testSubKey()
{
    return QStringLiteral("Software\\my_dock_tests\\InstallerOptions");
}

/// 测试专用子键的父键，用例结束后一并清理。
QString testParentKey()
{
    return QStringLiteral("Software\\my_dock_tests");
}

/// 测试专用值名。
QString testValueName()
{
    return QStringLiteral("InstallerAutoStart_test");
}

/**
 * @brief 构造指向测试子键的目标。
 * @return 测试目标。
 */
my_dock::win::InstallerOptionsTarget makeTarget()
{
    my_dock::win::InstallerOptionsTarget target;
    target.subKey = testSubKey();
    target.valueName = testValueName();
    return target;
}

/**
 * @brief 在测试子键下写一个原始类型的值。
 * @param type 注册表值类型。
 * @param data 数据首地址。
 * @param bytes 数据字节数。
 * @return 写入成功返回 true。
 */
bool writeRawValue(DWORD type, const void* data, DWORD bytes)
{
    const std::wstring subKey = testSubKey().toStdWString();
    const std::wstring valueName = testValueName().toStdWString();
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
    {
        return false;
    }
    const LSTATUS status =
        RegSetValueExW(key, valueName.c_str(), 0, type, static_cast<const BYTE*>(data), bytes);
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

/**
 * @brief 写一个 REG_DWORD 测试值。
 * @param value 写入的数值。
 * @return 写入成功返回 true。
 */
bool writeDword(DWORD value)
{
    return writeRawValue(REG_DWORD, &value, sizeof(value));
}

/**
 * @brief 判断测试值是否还在。
 * @return 值存在（任意类型）返回 true。
 */
bool testValueExists()
{
    const std::wstring subKey = testSubKey().toStdWString();
    const std::wstring valueName = testValueName().toStdWString();
    return RegGetValueW(HKEY_CURRENT_USER, subKey.c_str(), valueName.c_str(), RRF_RT_ANY, nullptr,
                        nullptr, nullptr) == ERROR_SUCCESS;
}

/**
 * @brief 删掉测试值、测试子键与父键（不递归，键里有别的内容时删除失败属于用例自身问题）。
 */
void removeTestRegistry()
{
    RegDeleteKeyValueW(HKEY_CURRENT_USER, testSubKey().toStdWString().c_str(),
                       testValueName().toStdWString().c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, testSubKey().toStdWString().c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, testParentKey().toStdWString().c_str());
}

/**
 * @brief 配置文件路径。
 * @param dir 临时目录。
 * @return `<dir>/dock.json`。
 */
QString configPath(const QTemporaryDir& dir)
{
    return QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));
}
}  // namespace

/**
 * @brief InstallerOptions 测试夹具。
 */
class InstallerOptionsTest : public QObject
{
    Q_OBJECT

private slots:
    /// 每个用例前清掉可能残留的测试值。
    void init();

    /// 每个用例后清掉测试值与测试键。
    void cleanup();

    /// 值不存在时是 Absent，且不写错误文本。
    void read_missingIsAbsent();

    /// DWORD 1 是 Enabled，0 是 Disabled。
    void read_dwordMapsToEnabledAndDisabled();

    /// 值类型是字符串时是 Invalid，不能当成「没勾」。
    void read_stringValueIsInvalid();

    /// 删除是幂等的：值不存在时也成功。
    void clear_removesValueAndIsIdempotent();

    /// 没有值时采纳不改配置。
    void adopt_absentLeavesConfigUnchanged();

    /// 勾选时写 autoStart=true 并落盘，值被删除。
    void adopt_enabledWritesConfigAndClearsValue();

    /// 不勾时把配置里已开的 autoStart 改回 false。
    void adopt_disabledOverridesEnabledConfig();

    /// 配置读失败时不采纳、不删值。
    void adopt_loadFailedKeepsValue();

    /// 无效类型的值被删除，配置不变。
    void adopt_invalidValueIsDiscarded();
};

void InstallerOptionsTest::init()
{
    removeTestRegistry();
}

void InstallerOptionsTest::cleanup()
{
    removeTestRegistry();
}

void InstallerOptionsTest::read_missingIsAbsent()
{
    QString error = QStringLiteral("stale");
    QCOMPARE(my_dock::win::readInstallerAutoStart(makeTarget(), &error),
             my_dock::win::InstallerAutoStartState::Absent);
    QVERIFY2(error.isEmpty(), qPrintable(error));
}

void InstallerOptionsTest::read_dwordMapsToEnabledAndDisabled()
{
    QVERIFY(writeDword(1));
    QCOMPARE(my_dock::win::readInstallerAutoStart(makeTarget()),
             my_dock::win::InstallerAutoStartState::Enabled);
    QVERIFY(writeDword(0));
    QCOMPARE(my_dock::win::readInstallerAutoStart(makeTarget()),
             my_dock::win::InstallerAutoStartState::Disabled);
}

void InstallerOptionsTest::read_stringValueIsInvalid()
{
    const std::wstring text = L"1";
    QVERIFY(writeRawValue(REG_SZ, text.c_str(),
                          static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t))));
    QCOMPARE(my_dock::win::readInstallerAutoStart(makeTarget()),
             my_dock::win::InstallerAutoStartState::Invalid);
}

void InstallerOptionsTest::clear_removesValueAndIsIdempotent()
{
    QVERIFY(writeDword(1));
    QString error;
    QVERIFY2(my_dock::win::clearInstallerAutoStart(makeTarget(), &error), qPrintable(error));
    QVERIFY(!testValueExists());
    QVERIFY2(my_dock::win::clearInstallerAutoStart(makeTarget(), &error), qPrintable(error));
}

void InstallerOptionsTest::adopt_absentLeavesConfigUnchanged()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    my_dock::core::DockModel model(configPath(dir));
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    QCOMPARE(my_dock::win::adoptInstallerAutoStart(model, makeTarget(), &error),
             my_dock::win::InstallerAdoptResult::NotPresent);
    QVERIFY(!model.settings().autoStart);
}

void InstallerOptionsTest::adopt_enabledWritesConfigAndClearsValue()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    my_dock::core::DockModel model(configPath(dir));
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QVERIFY(writeDword(1));

    QCOMPARE(my_dock::win::adoptInstallerAutoStart(model, makeTarget(), &error),
             my_dock::win::InstallerAdoptResult::Adopted);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(model.settings().autoStart);
    QVERIFY(!testValueExists());

    // 落盘校验：重新加载得到同样的选择
    my_dock::core::DockModel reloaded(configPath(dir));
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QVERIFY(reloaded.settings().autoStart);
}

void InstallerOptionsTest::adopt_disabledOverridesEnabledConfig()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    my_dock::core::DockModel model(configPath(dir));
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    my_dock::core::DockSettings settings = model.settings();
    settings.autoStart = true;
    model.setSettings(settings);
    QVERIFY2(model.save(&error), qPrintable(error));
    QVERIFY(writeDword(0));

    QCOMPARE(my_dock::win::adoptInstallerAutoStart(model, makeTarget(), &error),
             my_dock::win::InstallerAdoptResult::Adopted);
    QVERIFY(!model.settings().autoStart);
    QVERIFY(!testValueExists());

    my_dock::core::DockModel reloaded(configPath(dir));
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QVERIFY(!reloaded.settings().autoStart);
}

void InstallerOptionsTest::adopt_loadFailedKeepsValue()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = configPath(dir);
    const QByteArray corrupt = QByteArrayLiteral("{ not json");
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(corrupt), static_cast<qint64>(corrupt.size()));
    }
    my_dock::core::DockModel model(path);
    QVERIFY(!model.load());
    QVERIFY(model.loadFailed());
    QVERIFY(writeDword(1));

    QString error;
    QCOMPARE(my_dock::win::adoptInstallerAutoStart(model, makeTarget(), &error),
             my_dock::win::InstallerAdoptResult::SkippedLoadFailed);
    QVERIFY(testValueExists());

    // 配置文件必须保持原样，不能被默认设置覆盖
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), corrupt);
}

void InstallerOptionsTest::adopt_invalidValueIsDiscarded()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    my_dock::core::DockModel model(configPath(dir));
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    const std::wstring text = L"yes";
    QVERIFY(writeRawValue(REG_SZ, text.c_str(),
                          static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t))));

    QCOMPARE(my_dock::win::adoptInstallerAutoStart(model, makeTarget(), &error),
             my_dock::win::InstallerAdoptResult::DiscardedInvalid);
    QVERIFY(!testValueExists());
    QVERIFY(!model.settings().autoStart);
}

QTEST_GUILESS_MAIN(InstallerOptionsTest)
#include "tst_installeroptions.moc"
