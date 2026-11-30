/**
 * @file   InstallerOptions.cpp
 * @brief  安装器选项交接的 Win32 注册表实现。
 *
 * @details
 * 只读写 `HKCU` 下的一个 REG_DWORD 值：`RegGetValueW` 读、`RegDeleteKeyValueW` 删。
 * 采纳流程固定为「读值 → 写配置并落盘 → 删值」，落盘失败时不删值，保证安装器的选择
 * 至少被成功采纳一次。
 */
#include <QCoreApplication>
#include <QLoggingCategory>
#include <QString>

#include "core/AppRegistryKeys.hpp"
#include "core/DockModel.hpp"
#include "core/DockSettings.hpp"
#include "core/ErrorReport.hpp"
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

namespace my_dock::win
{
using my_dock::core::setError;

Q_LOGGING_CATEGORY(lcInstallerOptions, "mydock.win.installeroptions")

namespace
{
/**
 * @brief 本模块的翻译上下文。
 * @return 固定的上下文名：本文件是自由函数集合，没有 `tr()` 可用。
 */
const char* translateContext()
{
    return "my_dock::win::InstallerOptions";
}

/**
 * @brief 取实际生效的子键。
 * @param target 调用方给的目标，`subKey` 为空表示用生产子键。
 * @return 子键的宽字符串。
 */
std::wstring resolvedSubKey(const InstallerOptionsTarget& target)
{
    return target.subKey.isEmpty() ? std::wstring(core::kAppRegistrySubKey)
                                   : target.subKey.toStdWString();
}

/**
 * @brief 取实际生效的值名。
 * @param target 调用方给的目标，`valueName` 为空表示用生产值名。
 * @return 值名的宽字符串。
 */
std::wstring resolvedValueName(const InstallerOptionsTarget& target)
{
    return target.valueName.isEmpty() ? std::wstring(core::kInstallerAutoStartValueName)
                                      : target.valueName.toStdWString();
}

/**
 * @brief 拼一条带错误码的中文原因。
 * @param action 失败的动作描述。
 * @param code Win32 错误码。
 * @return 形如「读取安装器选项失败（错误码 5）」的文本。
 */
QString failureText(const char* action, LSTATUS code)
{
    return QCoreApplication::translate(translateContext(), "%1（错误码 %2）")
        .arg(QCoreApplication::translate(translateContext(), action))
        .arg(static_cast<qint64>(code));
}
}  // namespace

InstallerAutoStartState readInstallerAutoStart(const InstallerOptionsTarget& target, QString* error)
{
    setError(error, QString());
    const std::wstring subKey = resolvedSubKey(target);
    const std::wstring valueName = resolvedValueName(target);

    DWORD value = 0;
    DWORD size = sizeof(value);
    const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, subKey.c_str(), valueName.c_str(),
                                        RRF_RT_REG_DWORD, nullptr, &value, &size);
    if (status == ERROR_SUCCESS)
    {
        return value != 0 ? InstallerAutoStartState::Enabled : InstallerAutoStartState::Disabled;
    }
    if (status == ERROR_FILE_NOT_FOUND)
    {
        return InstallerAutoStartState::Absent;
    }
    // RRF_RT_REG_DWORD 限定了类型：值存在但不是 DWORD 时返回 ERROR_UNSUPPORTED_TYPE；
    // 数据长度不足 4 字节时返回 ERROR_MORE_DATA / ERROR_INVALID_DATA，同样按无效值处理
    if (status == ERROR_UNSUPPORTED_TYPE || status == ERROR_INVALID_DATA ||
        status == ERROR_MORE_DATA)
    {
        return InstallerAutoStartState::Invalid;
    }
    setError(error,
             failureText(QT_TRANSLATE_NOOP("my_dock::win::InstallerOptions", "读取安装器选项失败"),
                         status));
    return InstallerAutoStartState::Error;
}

bool clearInstallerAutoStart(const InstallerOptionsTarget& target, QString* error)
{
    setError(error, QString());
    const std::wstring subKey = resolvedSubKey(target);
    const std::wstring valueName = resolvedValueName(target);
    const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, subKey.c_str(), valueName.c_str());
    if (status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND)
    {
        return true;
    }
    setError(error,
             failureText(QT_TRANSLATE_NOOP("my_dock::win::InstallerOptions", "删除安装器选项失败"),
                         status));
    return false;
}

InstallerAdoptResult adoptInstallerAutoStart(core::DockModel& model,
                                             const InstallerOptionsTarget& target, QString* error)
{
    setError(error, QString());
    QString readError;
    const InstallerAutoStartState state = readInstallerAutoStart(target, &readError);
    switch (state)
    {
        case InstallerAutoStartState::Absent:
            return InstallerAdoptResult::NotPresent;
        case InstallerAutoStartState::Error:
            setError(error, readError);
            return InstallerAdoptResult::Failed;
        case InstallerAutoStartState::Invalid:
        {
            // 类型不对的值无法表达任何选择：删掉，避免每次启动都报同一个问题
            qCWarning(lcInstallerOptions) << "installer autostart value has invalid type";
            if (!clearInstallerAutoStart(target, error))
            {
                return InstallerAdoptResult::Failed;
            }
            return InstallerAdoptResult::DiscardedInvalid;
        }
        case InstallerAutoStartState::Enabled:
        case InstallerAutoStartState::Disabled:
            break;
    }

    // 配置没加载成功时内存里是默认设置，save() 会拒绝写盘；此时删值等于丢掉安装器的选择
    if (model.loadFailed())
    {
        return InstallerAdoptResult::SkippedLoadFailed;
    }

    const bool enabled = state == InstallerAutoStartState::Enabled;
    core::DockSettings settings = model.settings();
    settings.autoStart = enabled;
    model.setSettings(settings);
    if (!model.save(error))
    {
        // 保留注册表值：下次启动再采纳一次，用户在安装向导里的选择不会丢
        return InstallerAdoptResult::Failed;
    }
    if (!clearInstallerAutoStart(target, error))
    {
        return InstallerAdoptResult::Failed;
    }
    qCInfo(lcInstallerOptions) << "adopted installer autostart option:" << enabled;
    return InstallerAdoptResult::Adopted;
}
}  // namespace my_dock::win
