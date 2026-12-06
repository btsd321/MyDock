/**
 * @file   AppLaunch.cpp
 * @brief  AppLaunch 的实现：本地应用程序「先激活、再启动」，其余目标交回调用方。
 */
#include <QFileInfo>
#include <QString>

#include "core/RunningMatch.hpp"
#include "win/input/RunningApps.hpp"
#include "win/shell/AppLaunch.hpp"
#include "win/shell/ShellLaunch.hpp"
#include "win/shell/Shortcut.hpp"

namespace my_dock::win
{
namespace
{
/**
 * @brief 判断路径是不是「应用程序」（.exe）。
 * @param path 路径。
 * @return 后缀为 exe（不区分大小写）返回 true。
 */
bool isExecutablePath(const QString& path)
{
    const QFileInfo info(path);
    return info.isFile() && info.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) == 0;
}

/**
 * @brief 取用于「是否已在运行」比较的进程路径。
 * @param path 条目 target（可能是 exe、.lnk 或其它本地文件）。
 * @return 参与比较的路径；不是应用程序时返回空串。
 * @note `.lnk` 解析到它指向的 exe：启动时仍用 .lnk 本身，让 shell 套用快捷方式里的参数。
 */
QString matchableProcessPath(const QString& path)
{
    if (isExecutablePath(path))
    {
        return path;
    }
    const QFileInfo info(path);
    if (info.isFile() && info.suffix().compare(QStringLiteral("lnk"), Qt::CaseInsensitive) == 0)
    {
        const QString resolved = resolveShortcutTarget(path);
        if (isExecutablePath(resolved))
        {
            return resolved;
        }
    }
    return QString();
}
}  // namespace

OpenPathResult openPathPreferRunning(const QString& target, QString* error)
{
    const QString trimmed = target.trimmed();
    if (trimmed.isEmpty())
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("目标为空");
        }
        return OpenPathResult::Failed;
    }

    // 非本地路径（shell: / ms-settings: / URL）：交给调用方保持原行为
    const QFileInfo targetInfo(trimmed);
    if (!targetInfo.exists() && !targetInfo.isSymLink())
    {
        return OpenPathResult::NotLocal;
    }

    const QString processPath = matchableProcessPath(trimmed);
    if (!processPath.isEmpty())
    {
        const QString pathKey = core::processPathKey(processPath);
        const auto handle = findWindowForPathKey(enumerateRunningWindows(), pathKey);
        if (handle.has_value())
        {
            QString activateError;
            if (activateWindow(*handle, &activateError))
            {
                return OpenPathResult::Activated;
            }
            // 前置被拒（前台锁定、目标进程无响应等）：不把它当失败，继续走启动，
            // 至少让用户还能得到一个实例；原因留给调用方记日志
            if (error != nullptr)
            {
                *error = activateError;
            }
        }
    }

    QString launchError;
    if (shellLaunchPath(trimmed, &launchError))
    {
        if (error != nullptr)
        {
            error->clear();
        }
        return OpenPathResult::Launched;
    }
    if (error != nullptr)
    {
        *error = launchError;
    }
    return OpenPathResult::Failed;
}
}  // namespace my_dock::win
