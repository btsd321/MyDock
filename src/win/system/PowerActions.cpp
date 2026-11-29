/**
 * @file   PowerActions.cpp
 * @brief  电源动作的 Win32 / shutdown.exe 实现。
 *
 * @details
 * 锁定、睡眠、注销直接调用系统 API；重启与关机复用 shutdown.exe（与开始菜单行为一致）。
 * 睡眠调用 SetSuspendState 前必须启用 SeShutdownPrivilege：普通用户拥有该特权但默认禁用，
 * 这里只在当前进程令牌上启用，不涉及提权。
 *
 * @note 所有函数都不做二次确认，确认逻辑由 UI 层负责。
 *
 * @warning 重启/关机一旦发起就无法撤销，调用前必须让用户明确确认。
 */
#include <QProcess>
#include <QStringList>

#include "win/system/PowerActions.hpp"

// clang-format off
// windows.h 与 powrprof.h 有顺序依赖，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <powrprof.h>
// clang-format on

namespace my_dock::win
{
namespace
{
/**
 * @brief 记录错误描述。
 * @param error 可选输出参数。
 * @param message 错误文本。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 通过 shutdown.exe 发起重启或关机。
 * @param arguments 传给 shutdown.exe 的参数。
 * @param error 可选错误输出。
 * @return 进程成功启动返回 true。
 */
bool runShutdownCommand(const QStringList& arguments, QString* error)
{
    if (!QProcess::startDetached(QStringLiteral("shutdown.exe"), arguments))
    {
        setError(error, QStringLiteral("无法启动 shutdown.exe"));
        return false;
    }
    return true;
}

/**
 * @brief 为当前进程令牌启用关机特权（SetSuspendState 的前置条件）。
 * @param error 可选错误输出。
 * @return 已启用返回 true。
 * @note 普通用户默认拥有该特权但处于禁用状态，这里只启用、不提权，不需要管理员。
 */
bool enableShutdownPrivilege(QString* error)
{
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token) == 0)
    {
        setError(error, QStringLiteral("打开进程令牌失败"));
        return false;
    }

    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bool enabled =
        LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &privileges.Privileges[0].Luid) != 0;
    if (enabled)
    {
        // AdjustTokenPrivileges 返回非零也可能没生效，必须再看 GetLastError
        enabled = AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr) != 0 &&
                  GetLastError() == ERROR_SUCCESS;
    }
    CloseHandle(token);

    if (!enabled)
    {
        setError(error, QStringLiteral("启用关机特权失败"));
    }
    return enabled;
}
}  // namespace

bool performPowerAction(PowerAction action, QString* error)
{
    switch (action)
    {
        case PowerAction::Lock:
            if (LockWorkStation() == 0)
            {
                setError(error, QStringLiteral("锁定工作站失败"));
                return false;
            }
            return true;
        case PowerAction::Sleep:
            if (!enableShutdownPrivilege(error))
            {
                return false;
            }
            if (SetSuspendState(FALSE, FALSE, FALSE) == 0)
            {
                setError(error, QStringLiteral("进入睡眠失败"));
                return false;
            }
            return true;
        case PowerAction::SignOut:
            if (ExitWindowsEx(EWX_LOGOFF, 0) == 0)
            {
                setError(error, QStringLiteral("注销失败"));
                return false;
            }
            return true;
        case PowerAction::Restart:
            return runShutdownCommand(
                {QStringLiteral("/r"), QStringLiteral("/t"), QStringLiteral("0")}, error);
        case PowerAction::Shutdown:
            return runShutdownCommand(
                {QStringLiteral("/s"), QStringLiteral("/t"), QStringLiteral("0")}, error);
    }
    setError(error, QStringLiteral("未知的电源动作"));
    return false;
}
QString powerActionKey(PowerAction action)
{
    switch (action)
    {
        case PowerAction::Lock:
            return QStringLiteral("lock");
        case PowerAction::Sleep:
            return QStringLiteral("sleep");
        case PowerAction::SignOut:
            return QStringLiteral("signout");
        case PowerAction::Restart:
            return QStringLiteral("restart");
        case PowerAction::Shutdown:
            return QStringLiteral("shutdown");
    }
    return {};
}

bool powerActionFromKey(const QString& key, PowerAction* action)
{
    if (action == nullptr)
    {
        return false;
    }
    // 键很少：逐个 compare 比建表更直观，也不引入静态初始化
    if (key.compare(QStringLiteral("lock"), Qt::CaseInsensitive) == 0)
    {
        *action = PowerAction::Lock;
        return true;
    }
    if (key.compare(QStringLiteral("sleep"), Qt::CaseInsensitive) == 0)
    {
        *action = PowerAction::Sleep;
        return true;
    }
    if (key.compare(QStringLiteral("signout"), Qt::CaseInsensitive) == 0)
    {
        *action = PowerAction::SignOut;
        return true;
    }
    if (key.compare(QStringLiteral("restart"), Qt::CaseInsensitive) == 0)
    {
        *action = PowerAction::Restart;
        return true;
    }
    if (key.compare(QStringLiteral("shutdown"), Qt::CaseInsensitive) == 0)
    {
        *action = PowerAction::Shutdown;
        return true;
    }
    return false;
}
}  // namespace my_dock::win
