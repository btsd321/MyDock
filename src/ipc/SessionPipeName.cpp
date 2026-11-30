/**
 * @file   SessionPipeName.cpp
 * @brief  会话范围管道名的实现。
 *
 * @details
 * 用户名与会话号都只用环境变量与 kernel32，不依赖 Shell 或 WTS 库，
 * 保证辅助进程在没有加载额外 DLL 的情况下也能算出与 dock 相同的名字。
 */

#include <QDir>
#include <QtGlobal>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "ipc/SessionPipeName.hpp"

namespace my_dock::ipc
{
namespace
{
/**
 * @brief 判断候选名字是否可用。
 * @param name 候选名字。
 * @return 去掉首尾空白后非空返回 true。
 */
bool isUsableName(const QString& name)
{
    return !name.trimmed().isEmpty();
}

/**
 * @brief 取 `USERPROFILE` 目录名作为用户名兜底。
 * @return 目录名；取不到时返回空串。
 */
QString userNameFromProfile()
{
    const QString profile = qEnvironmentVariable("USERPROFILE");
    if (profile.isEmpty())
    {
        return QString();
    }
    return QDir(profile).dirName();
}
}  // namespace

QString currentUserName()
{
    // 先环境变量：dock 拉起子进程时环境被继承，两端必然算出同一个名字
    const QString fromEnvironment = qEnvironmentVariable("USERNAME");
    if (isUsableName(fromEnvironment))
    {
        return fromEnvironment.trimmed();
    }
    // 降级一：用户配置目录名（域账号等场景 USERNAME 偶尔缺失）
    const QString fromProfile = userNameFromProfile();
    if (isUsableName(fromProfile))
    {
        return fromProfile.trimmed();
    }
    // 降级二：固定占位名。宁可两端都算成 user 也不要抛错，否则辅助进程起不来
    return QStringLiteral("user");
}

QString currentSessionId()
{
#ifdef Q_OS_WIN
    DWORD sessionId = 0;
    // 与 KDSingleApplication 单实例套接字的口径一致：当前进程所在会话
    if (::ProcessIdToSessionId(::GetCurrentProcessId(), &sessionId) != FALSE)
    {
        return QString::number(static_cast<qulonglong>(sessionId));
    }
    // 降级一：活动控制台会话号；服务或会话 0 下可能不可用
    const DWORD consoleSession = ::WTSGetActiveConsoleSessionId();
    if (consoleSession != 0xFFFFFFFFU)
    {
        return QString::number(static_cast<qulonglong>(consoleSession));
    }
#endif
    // 降级二：固定 0。两端都会走到这里，名字依旧一致
    return QStringLiteral("0");
}

QString sessionScopedPipeName(QStringView prefix)
{
    return prefix.toString() + QLatin1Char('-') + currentUserName() + QLatin1Char('-') +
           currentSessionId();
}
}  // namespace my_dock::ipc
