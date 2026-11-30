/**
 * @file   tst_desktopiconsguard.cpp
 * @brief  win::DesktopIconsGuard 用例：「由 dock 隐藏」标记的注册表读写与恢复决策。
 *
 * @details
 * 两组用例互不依赖真实桌面：
 * - 标记读写走 `Software\my_dock_tests\DesktopIconsGuard` 测试子键，不碰契约位置
 *   `Software\btsd321\my_dock`，每个用例前后删掉值、子键与父键；
 * - 恢复决策注入 `FakeDesktop`（内存里的「桌面可见性 + 标记」），每次切换都计数，
 *   断言「该切的切了一次、不该切的一次都没切」。
 */
#include <QString>
#include <optional>

#include <QtTest/QtTest>

#include "core/AppRegistryKeys.hpp"
#include "win/shell/DesktopIconsGuard.hpp"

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
/**
 * @brief 测试专用子键。
 * @return 不在契约位置下的子键。
 */
QString testSubKey()
{
    return QStringLiteral("Software\\my_dock_tests\\DesktopIconsGuard");
}

/**
 * @brief 测试子键的父键，用例结束后一并清理。
 * @return 父键路径。
 */
QString testParentKey()
{
    return QStringLiteral("Software\\my_dock_tests");
}

/**
 * @brief 测试专用值名。
 * @return 值名。
 */
QString testValueName()
{
    return QStringLiteral("DesktopIconsHiddenByDockTest");
}

/**
 * @brief 构造指向测试子键的标记位置。
 * @return 测试位置。
 */
my_dock::win::DesktopIconsMarkerTarget testTarget()
{
    my_dock::win::DesktopIconsMarkerTarget target;
    target.subKey = testSubKey();
    target.valueName = testValueName();
    return target;
}

/**
 * @brief 删除测试值、测试子键与父键（不递归），忽略「本来就不存在」。
 */
void removeTestRegistry()
{
    HKEY key = nullptr;
    const std::wstring subKey = testSubKey().toStdWString();
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS)
    {
        RegDeleteValueW(key, testValueName().toStdWString().c_str());
        RegCloseKey(key);
    }
    // 先删叶子键再删父键：RegDeleteKey 不递归
    RegDeleteKeyW(HKEY_CURRENT_USER, subKey.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, testParentKey().toStdWString().c_str());
}

/**
 * @brief 在测试位置写一个 REG_SZ 值，构造「类型不对」。
 * @return 写入成功返回 true。
 */
bool writeStringValue()
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, testSubKey().toStdWString().c_str(), 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS)
    {
        return false;
    }
    const std::wstring text = L"1";
    const LSTATUS status = RegSetValueExW(key, testValueName().toStdWString().c_str(), 0, REG_SZ,
                                          reinterpret_cast<const BYTE*>(text.c_str()),
                                          static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

/**
 * @brief 读测试位置上的 DWORD 值。
 * @return 存在时返回数值，不存在或类型不对返回 nullopt。
 */
std::optional<quint32> readTestDword()
{
    DWORD value = 0;
    DWORD size = static_cast<DWORD>(sizeof(value));
    const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, testSubKey().toStdWString().c_str(),
                                        testValueName().toStdWString().c_str(), RRF_RT_REG_DWORD,
                                        nullptr, &value, &size);
    if (status != ERROR_SUCCESS)
    {
        return std::nullopt;
    }
    return static_cast<quint32>(value);
}

/**
 * @brief 内存里的假桌面与假标记：记录每次切换，可按需注入失败。
 */
struct FakeDesktop
{
    bool visible{true};            ///< 当前桌面图标是否可见
    bool marker{false};            ///< 标记是否存在
    bool failQueryVisible{false};  ///< 为真时 isVisible 返回 nullopt
    bool failSetVisible{false};    ///< 为真时 setVisible 返回 false
    bool failQueryMarker{false};   ///< 为真时 queryMarker 返回 nullopt
    bool failWriteMarker{false};   ///< 为真时 writeMarker 返回 false
    qint32 setVisibleCalls{0};     ///< setVisible 被调用的次数
    qint32 writeMarkerCalls{0};    ///< writeMarker 被调用的次数

    /**
     * @brief 生成指向本对象的操作集。
     * @return 四个操作都已填好的 `DesktopIconsOps`；本对象必须比返回值活得久。
     */
    my_dock::win::DesktopIconsOps ops()
    {
        my_dock::win::DesktopIconsOps result;
        result.isVisible = [this](QString* error) -> std::optional<bool>
        {
            if (failQueryVisible)
            {
                *error = QStringLiteral("假查询失败");
                return std::nullopt;
            }
            return visible;
        };
        result.setVisible = [this](bool target, QString* error)
        {
            ++setVisibleCalls;
            if (failSetVisible)
            {
                *error = QStringLiteral("假切换失败");
                return false;
            }
            visible = target;
            return true;
        };
        result.queryMarker = [this](QString* error) -> std::optional<bool>
        {
            if (failQueryMarker)
            {
                *error = QStringLiteral("假读标记失败");
                return std::nullopt;
            }
            return marker;
        };
        result.writeMarker = [this](bool set, QString* error)
        {
            ++writeMarkerCalls;
            if (failWriteMarker)
            {
                *error = QStringLiteral("假写标记失败");
                return false;
            }
            marker = set;
            return true;
        };
        return result;
    }
};
}  // namespace

using my_dock::win::DesktopIconsGuard;
using my_dock::win::DesktopIconsRestore;
using my_dock::win::DesktopIconsSetResult;

/**
 * @brief DesktopIconsGuard 测试夹具。
 */
class DesktopIconsGuardTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 每个用例前清掉可能残留的测试键。
     */
    void init();

    /**
     * @brief 每个用例后清掉测试键，注册表不残留。
     */
    void cleanup();

    /**
     * @brief 默认位置必须等于契约头里的常量。
     */
    void defaults_matchContractHeader();

    /**
     * @brief 子键与值都不存在时报「无标记」，不是错误。
     */
    void query_missing_isFalse();

    /**
     * @brief 写入后读回 true，数据是 REG_DWORD 1。
     */
    void write_set_storesDwordOne();

    /**
     * @brief 删除幂等：删掉后再删仍成功，子键不存在时也成功。
     */
    void write_clear_isIdempotent();

    /**
     * @brief 值类型不是 REG_DWORD 时报读取失败，不能当成标记。
     */
    void query_wrongType_isError();

    /**
     * @brief 经守卫隐藏成功写标记，显示成功删标记。
     */
    void setVisible_hideThenShow_tracksMarker();

    /**
     * @brief 切换失败时不动标记。
     */
    void setVisible_failure_leavesMarkerUntouched();

    /**
     * @brief 切换成功但写标记失败时报 AppliedMarkerFailed，并带原因。
     */
    void setVisible_markerFailure_isReported();

    /**
     * @brief 没有标记：不读桌面也不切换（用户自己藏的图标不动）。
     */
    void restore_noMarker_doesNothing();

    /**
     * @brief 有标记且隐藏：显示一次并删标记；再调用不再切换（幂等）。
     */
    void restore_markedHidden_restoresOnce();

    /**
     * @brief 有标记但已可见：只删标记，不切换。
     */
    void restore_markedVisible_onlyClearsMarker();

    /**
     * @brief 显示失败时保留标记，下次可以重试成功。
     */
    void restore_showFailure_keepsMarkerForRetry();

    /**
     * @brief 读不到标记或读不到桌面状态时不切换。
     */
    void restore_queryFailure_doesNotToggle();

    /**
     * @brief 操作集不完整时报失败而不是崩溃。
     */
    void restore_incompleteOps_fails();
};

void DesktopIconsGuardTest::init()
{
    removeTestRegistry();
}

void DesktopIconsGuardTest::cleanup()
{
    removeTestRegistry();
}

void DesktopIconsGuardTest::defaults_matchContractHeader()
{
    QCOMPARE(my_dock::win::desktopIconsMarkerSubKey(),
             QString::fromWCharArray(my_dock::core::kAppRegistrySubKey));
    QCOMPARE(my_dock::win::desktopIconsMarkerValueName(),
             QStringLiteral("DesktopIconsHiddenByDock"));
}

void DesktopIconsGuardTest::query_missing_isFalse()
{
    QString error = QStringLiteral("stale");
    const std::optional<bool> marked = my_dock::win::queryDesktopIconsMarker(testTarget(), &error);
    QVERIFY2(marked.has_value(), qPrintable(error));
    QVERIFY(!marked.value());
    QVERIFY2(error.isEmpty(), qPrintable(error));
}

void DesktopIconsGuardTest::write_set_storesDwordOne()
{
    QString error;
    QVERIFY2(my_dock::win::writeDesktopIconsMarker(true, testTarget(), &error), qPrintable(error));
    const std::optional<quint32> stored = readTestDword();
    QVERIFY(stored.has_value());
    QCOMPARE(stored.value(), quint32(1));
    const std::optional<bool> marked = my_dock::win::queryDesktopIconsMarker(testTarget(), &error);
    QVERIFY2(marked.has_value() && marked.value(), qPrintable(error));
}

void DesktopIconsGuardTest::write_clear_isIdempotent()
{
    QString error;
    // 子键都不存在时删除也成功
    QVERIFY2(my_dock::win::writeDesktopIconsMarker(false, testTarget(), &error), qPrintable(error));

    QVERIFY2(my_dock::win::writeDesktopIconsMarker(true, testTarget(), &error), qPrintable(error));
    QVERIFY2(my_dock::win::writeDesktopIconsMarker(false, testTarget(), &error), qPrintable(error));
    QVERIFY(!readTestDword().has_value());
    QVERIFY2(my_dock::win::writeDesktopIconsMarker(false, testTarget(), &error), qPrintable(error));
    const std::optional<bool> marked = my_dock::win::queryDesktopIconsMarker(testTarget(), &error);
    QVERIFY(marked.has_value() && !marked.value());
}

void DesktopIconsGuardTest::query_wrongType_isError()
{
    QVERIFY(writeStringValue());
    QString error;
    QVERIFY(!my_dock::win::queryDesktopIconsMarker(testTarget(), &error).has_value());
    QVERIFY2(!error.isEmpty(), "类型不对时必须给出原因");
}

void DesktopIconsGuardTest::setVisible_hideThenShow_tracksMarker()
{
    FakeDesktop desktop;
    DesktopIconsGuard guard(desktop.ops());
    QString error;

    QCOMPARE(guard.setVisible(false, &error), DesktopIconsSetResult::Applied);
    QVERIFY(!desktop.visible);
    QVERIFY(desktop.marker);

    QCOMPARE(guard.setVisible(true, &error), DesktopIconsSetResult::Applied);
    QVERIFY(desktop.visible);
    QVERIFY(!desktop.marker);
    QVERIFY2(error.isEmpty(), qPrintable(error));
}

void DesktopIconsGuardTest::setVisible_failure_leavesMarkerUntouched()
{
    FakeDesktop desktop;
    desktop.failSetVisible = true;
    DesktopIconsGuard guard(desktop.ops());
    QString error;

    QCOMPARE(guard.setVisible(false, &error), DesktopIconsSetResult::Failed);
    QVERIFY(!error.isEmpty());
    QVERIFY(!desktop.marker);
    QCOMPARE(desktop.writeMarkerCalls, 0);
}

void DesktopIconsGuardTest::setVisible_markerFailure_isReported()
{
    FakeDesktop desktop;
    desktop.failWriteMarker = true;
    DesktopIconsGuard guard(desktop.ops());
    QString error;

    QCOMPARE(guard.setVisible(false, &error), DesktopIconsSetResult::AppliedMarkerFailed);
    QVERIFY(!desktop.visible);
    QCOMPARE(error, QStringLiteral("假写标记失败"));
}

void DesktopIconsGuardTest::restore_noMarker_doesNothing()
{
    FakeDesktop desktop;
    desktop.visible = false;  // 用户自己藏的
    // 读桌面若被调用就会失败：断言它根本没被调用
    desktop.failQueryVisible = true;
    DesktopIconsGuard guard(desktop.ops());
    QString error;

    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::NotNeeded);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(!desktop.visible);
    QCOMPARE(desktop.setVisibleCalls, 0);
    QCOMPARE(desktop.writeMarkerCalls, 0);
}

void DesktopIconsGuardTest::restore_markedHidden_restoresOnce()
{
    FakeDesktop desktop;
    desktop.visible = false;
    desktop.marker = true;
    DesktopIconsGuard guard(desktop.ops());
    QString error;

    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::Restored);
    QVERIFY(desktop.visible);
    QVERIFY(!desktop.marker);
    QCOMPARE(desktop.setVisibleCalls, 1);

    // 多个时机（close → aboutToQuit → ENDSESSION）重复触发：只做一次实际切换
    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::NotNeeded);
    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::NotNeeded);
    QCOMPARE(desktop.setVisibleCalls, 1);
}

void DesktopIconsGuardTest::restore_markedVisible_onlyClearsMarker()
{
    FakeDesktop desktop;
    desktop.visible = true;  // 用户运行期间自己从右键菜单显示了
    desktop.marker = true;
    DesktopIconsGuard guard(desktop.ops());
    QString error;

    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::AlreadyVisible);
    QVERIFY(!desktop.marker);
    QCOMPARE(desktop.setVisibleCalls, 0);
}

void DesktopIconsGuardTest::restore_showFailure_keepsMarkerForRetry()
{
    FakeDesktop desktop;
    desktop.visible = false;
    desktop.marker = true;
    desktop.failSetVisible = true;
    DesktopIconsGuard guard(desktop.ops());
    QString error;

    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::Failed);
    QCOMPARE(error, QStringLiteral("假切换失败"));
    QVERIFY(desktop.marker);
    QCOMPARE(desktop.writeMarkerCalls, 0);

    // 下一个时机资源管理器恢复正常：这次能恢复成功
    desktop.failSetVisible = false;
    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::Restored);
    QVERIFY(desktop.visible);
    QVERIFY(!desktop.marker);
}

void DesktopIconsGuardTest::restore_queryFailure_doesNotToggle()
{
    FakeDesktop desktop;
    desktop.visible = false;
    desktop.marker = true;
    desktop.failQueryMarker = true;
    DesktopIconsGuard guard(desktop.ops());
    QString error;

    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::Failed);
    QVERIFY(!error.isEmpty());
    QCOMPARE(desktop.setVisibleCalls, 0);

    desktop.failQueryMarker = false;
    desktop.failQueryVisible = true;
    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::Failed);
    QCOMPARE(error, QStringLiteral("假查询失败"));
    QCOMPARE(desktop.setVisibleCalls, 0);
    QVERIFY(desktop.marker);
}

void DesktopIconsGuardTest::restore_incompleteOps_fails()
{
    DesktopIconsGuard guard(my_dock::win::DesktopIconsOps{});
    QString error;
    QCOMPARE(guard.restoreIfHiddenByDock(&error), DesktopIconsRestore::Failed);
    QVERIFY(!error.isEmpty());
    QCOMPARE(guard.setVisible(false, &error), DesktopIconsSetResult::Failed);
    QVERIFY(!guard.isVisible(&error).has_value());
}

QTEST_GUILESS_MAIN(DesktopIconsGuardTest)

#include "tst_desktopiconsguard.moc"
