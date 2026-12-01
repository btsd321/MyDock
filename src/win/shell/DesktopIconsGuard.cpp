/**
 * @file   DesktopIconsGuard.cpp
 * @brief  「桌面图标由 dock 隐藏」标记的注册表实现与恢复决策。
 *
 * @details
 * 标记是 `HKCU` 下一个 REG_DWORD 值：读用 `RegGetValueW(RRF_RT_REG_DWORD)`，
 * 写用 `RegCreateKeyExW` + `RegSetValueExW`，删用 `RegOpenKeyExW` + `RegDeleteValueW`。
 * 根键固定 `HKEY_CURRENT_USER`，不需要提权。
 *
 * 恢复决策只依赖 `DesktopIconsOps` 的四个操作，不直接调用桌面或注册表，
 * 因此可以用假实现在用例里覆盖每一条分支。
 *
 * @note 值类型不是 REG_DWORD（`ERROR_UNSUPPORTED_TYPE`）按读取失败处理：
 *       这个值只该由 dock 写入，类型不对说明被别的程序改过，不能据此恢复桌面。
 */
#include <QCoreApplication>
#include <QLoggingCategory>
#include <QString>
#include <utility>

#include "core/AppRegistryKeys.hpp"
#include "core/ErrorReport.hpp"
#include "win/shell/DesktopIcons.hpp"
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

namespace my_dock::win
{
using my_dock::core::setError;

Q_LOGGING_CATEGORY(lcDesktopIconsGuard, "mydock.win.desktopiconsguard")

namespace
{
/// 标记写入的固定值：契约规定为 1。
constexpr DWORD kMarkerValue = 1;

/**
 * @brief 本模块的翻译上下文。
 * @return 固定的上下文名：自由函数没有 `tr()` 可用。
 */
const char* translateContext()
{
    return "my_dock::win::DesktopIconsGuard";
}

/**
 * @brief 把注册表 API 的错误码转成可读的中文提示。
 * @param code Win32 错误码。
 * @return `系统错误文本（错误码 N）`；系统没有对应文本时只给错误码。
 */
QString systemErrorText(LSTATUS code)
{
    const DWORD errorCode = static_cast<DWORD>(code);
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, errorCode, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    QString text;
    if (length > 0 && buffer != nullptr)
    {
        text = QString::fromWCharArray(buffer, static_cast<qsizetype>(length)).trimmed();
    }
    if (buffer != nullptr)
    {
        LocalFree(buffer);
    }
    if (text.isEmpty())
    {
        return QCoreApplication::translate(translateContext(), "错误码 %1").arg(errorCode);
    }
    return QCoreApplication::translate(translateContext(), "%1（错误码 %2）")
        .arg(text)
        .arg(errorCode);
}

/**
 * @brief 取实际生效的子键。
 * @param target 调用方给的位置，`subKey` 为空表示用契约值。
 * @return 子键文本。
 */
QString resolvedSubKey(const DesktopIconsMarkerTarget& target)
{
    return target.subKey.isEmpty() ? desktopIconsMarkerSubKey() : target.subKey;
}

/**
 * @brief 取实际生效的值名。
 * @param target 调用方给的位置，`valueName` 为空表示用契约值。
 * @return 值名文本。
 */
QString resolvedValueName(const DesktopIconsMarkerTarget& target)
{
    return target.valueName.isEmpty() ? desktopIconsMarkerValueName() : target.valueName;
}

/**
 * @brief 写入标记值（子键不存在时创建）。
 * @param subKey 子键（宽字符串，已转换好）。
 * @param name 值名（宽字符串，已转换好）。
 * @param error 可选错误输出。
 * @return 成功返回 true。
 */
bool setMarkerValue(const std::wstring& subKey, const std::wstring& name, QString* error)
{
    HKEY key = nullptr;
    LSTATUS status =
        RegCreateKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS)
    {
        setError(error,
                 QCoreApplication::translate(translateContext(), "创建桌面图标标记所在键失败：%1")
                     .arg(systemErrorText(status)));
        return false;
    }
    const DWORD value = kMarkerValue;
    status = RegSetValueExW(key, name.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
                            static_cast<DWORD>(sizeof(value)));
    RegCloseKey(key);
    if (status != ERROR_SUCCESS)
    {
        setError(error, QCoreApplication::translate(translateContext(), "写入桌面图标标记失败：%1")
                            .arg(systemErrorText(status)));
        return false;
    }
    return true;
}

/**
 * @brief 删除标记值；子键或值不存在都算成功。
 * @param subKey 子键（宽字符串，已转换好）。
 * @param name 值名（宽字符串，已转换好）。
 * @param error 可选错误输出。
 * @return 成功返回 true。
 */
bool deleteMarkerValue(const std::wstring& subKey, const std::wstring& name, QString* error)
{
    HKEY key = nullptr;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, KEY_SET_VALUE, &key);
    if (status == ERROR_FILE_NOT_FOUND)
    {
        return true;
    }
    if (status != ERROR_SUCCESS)
    {
        setError(error,
                 QCoreApplication::translate(translateContext(), "打开桌面图标标记所在键失败：%1")
                     .arg(systemErrorText(status)));
        return false;
    }
    status = RegDeleteValueW(key, name.c_str());
    RegCloseKey(key);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_SUCCESS)
    {
        return true;
    }
    setError(error, QCoreApplication::translate(translateContext(), "删除桌面图标标记失败：%1")
                        .arg(systemErrorText(status)));
    return false;
}
}  // namespace

QString desktopIconsMarkerSubKey()
{
    return QString::fromWCharArray(core::kAppRegistrySubKey);
}

QString desktopIconsMarkerValueName()
{
    return QString::fromWCharArray(core::kDesktopIconsHiddenByDockValueName);
}

std::optional<bool> queryDesktopIconsMarker(const DesktopIconsMarkerTarget& target, QString* error)
{
    setError(error, QString());
    const std::wstring subKey = resolvedSubKey(target).toStdWString();
    const std::wstring name = resolvedValueName(target).toStdWString();

    DWORD value = 0;
    DWORD size = static_cast<DWORD>(sizeof(value));
    const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, subKey.c_str(), name.c_str(),
                                        RRF_RT_REG_DWORD, nullptr, &value, &size);
    if (status == ERROR_FILE_NOT_FOUND)
    {
        return false;
    }
    if (status != ERROR_SUCCESS)
    {
        // ERROR_UNSUPPORTED_TYPE（值不是 REG_DWORD）也走这里：不能把来历不明的值当成 dock 的标记
        setError(error, QCoreApplication::translate(translateContext(), "读取桌面图标标记失败：%1")
                            .arg(systemErrorText(status)));
        return std::nullopt;
    }
    return true;
}

bool writeDesktopIconsMarker(bool set, const DesktopIconsMarkerTarget& target, QString* error)
{
    setError(error, QString());
    // 宽字符串转换放在打开注册表句柄之前：转换可能抛 std::bad_alloc，句柄打开期间抛出会泄漏
    const std::wstring subKey = resolvedSubKey(target).toStdWString();
    const std::wstring name = resolvedValueName(target).toStdWString();
    return set ? setMarkerValue(subKey, name, error) : deleteMarkerValue(subKey, name, error);
}

DesktopIconsOps systemDesktopIconsOps(const DesktopIconsMarkerTarget& target)
{
    DesktopIconsOps ops;
    ops.isVisible = [](QString* error)
    {
        return DesktopIcons::isVisible(error);
    };
    ops.setVisible = [](bool visible, QString* error)
    {
        return DesktopIcons::setVisible(visible, error);
    };
    ops.queryMarker = [target](QString* error)
    {
        return queryDesktopIconsMarker(target, error);
    };
    ops.writeMarker = [target](bool set, QString* error)
    {
        return writeDesktopIconsMarker(set, target, error);
    };
    return ops;
}

DesktopIconsGuard::DesktopIconsGuard(DesktopIconsOps ops) : m_ops(std::move(ops))
{
}

bool DesktopIconsGuard::opsComplete(QString* error) const
{
    if (m_ops.isVisible && m_ops.setVisible && m_ops.queryMarker && m_ops.writeMarker)
    {
        return true;
    }
    setError(error, QCoreApplication::translate(translateContext(), "桌面图标操作未配置完整"));
    return false;
}

std::optional<bool> DesktopIconsGuard::isVisible(QString* error) const
{
    if (!opsComplete(error))
    {
        return std::nullopt;
    }
    return m_ops.isVisible(error);
}

DesktopIconsSetResult DesktopIconsGuard::setVisible(bool visible, QString* error)
{
    if (!opsComplete(error))
    {
        return DesktopIconsSetResult::Failed;
    }
    if (!m_ops.setVisible(visible, error))
    {
        return DesktopIconsSetResult::Failed;
    }
    // 隐藏成功才写标记、显示成功才删标记：标记只记录 dock 真正完成的那次隐藏
    QString markerError;
    if (!m_ops.writeMarker(!visible, &markerError))
    {
        qCWarning(lcDesktopIconsGuard).noquote()
            << (visible ? "clear" : "set") << "desktop icons marker failed:" << markerError;
        setError(error, markerError);
        return DesktopIconsSetResult::AppliedMarkerFailed;
    }
    setError(error, QString());
    return DesktopIconsSetResult::Applied;
}

DesktopIconsRestore DesktopIconsGuard::restoreIfHiddenByDock(QString* error)
{
    setError(error, QString());
    if (!opsComplete(error))
    {
        return DesktopIconsRestore::Failed;
    }

    // 读不到标记时不恢复：分不清图标是不是 dock 藏的，宁可留给下一次
    const std::optional<bool> marked = m_ops.queryMarker(error);
    if (!marked.has_value())
    {
        return DesktopIconsRestore::Failed;
    }
    if (!marked.value())
    {
        return DesktopIconsRestore::NotNeeded;
    }

    const std::optional<bool> visible = m_ops.isVisible(error);
    if (!visible.has_value())
    {
        return DesktopIconsRestore::Failed;
    }

    // 已经可见说明用户在 dock 运行期间自己从右键菜单显示过：桌面不用动，只清掉过期标记。
    // 显示失败时保留标记，下一个恢复时机（退出、下次启动）还会再试
    const bool alreadyVisible = visible.value();
    if (!alreadyVisible && !m_ops.setVisible(true, error))
    {
        return DesktopIconsRestore::Failed;
    }
    if (!m_ops.writeMarker(false, error))
    {
        return DesktopIconsRestore::Failed;
    }
    qCInfo(lcDesktopIconsGuard) << (alreadyVisible ? "desktop icons already visible, marker cleared"
                                                   : "desktop icons restored");
    return alreadyVisible ? DesktopIconsRestore::AlreadyVisible : DesktopIconsRestore::Restored;
}
}  // namespace my_dock::win
