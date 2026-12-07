/**
 * @file   AppLaunch.cpp
 * @brief  AppLaunch 的实现：本地目标「先激活已运行窗口、再交给 shell 启动」，非本地目标交回调用方。
 */
#include <QDesktopServices>
#include <QString>
#include <QUrl>

#include "core/LaunchTarget.hpp"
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
 * @brief 取用于「是否已在运行」比较的进程路径。
 * @param path 条目 target（可能是 exe、.lnk 或其它本地文件）。
 * @return 参与比较的路径；不是应用程序时返回空串。
 * @note 只看后缀，不对目标做 stat：目标可能指向离线的 UNC 共享或未就绪的可移动盘。
 * @note `.lnk` 解析到它指向的 exe：启动时仍用 .lnk 本身，让 shell 套用快捷方式里的参数。
 */
QString matchableProcessPath(const QString& path)
{
    if (path.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive))
    {
        return path;
    }
    if (isShortcutPath(path))
    {
        const QString resolved = resolveShortcutTarget(path);
        if (resolved.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive))
        {
            return resolved;
        }
    }
    return QString();
}
}  // namespace

OpenPathResult openPathPreferRunning(const QString& target, QString* error)
{
    // 词法分类，不碰文件系统：本地绝对路径才走「激活 / shell 启动」，
    // shell: / ms-settings: / URL 这类交回调用方按原方式处理
    const core::LaunchTarget classified = core::analyzeLaunchTarget(target);
    if (classified.kind != core::LaunchTargetKind::LocalPath)
    {
        if (classified.kind == core::LaunchTargetKind::Empty)
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("目标为空");
            }
            return OpenPathResult::Failed;
        }
        return OpenPathResult::NotLocal;
    }

    QString activateError;
    const QString processPath = matchableProcessPath(classified.text);
    if (!processPath.isEmpty())
    {
        const RunningSnapshot snapshot = enumerateRunningWindows();
        const QString targetKey = core::processPathKey(processPath);
        const QString systemRootKey = core::processPathKey(qEnvironmentVariable("SystemRoot"));
        const auto handle = findWindowForTargetKey(snapshot, targetKey, systemRootKey);
        if (handle.has_value() && activateWindow(*handle, &activateError))
        {
            return OpenPathResult::Activated;
        }
    }

    QString launchError;
    if (shellLaunchPath(classified.text, &launchError))
    {
        // 前置被拒（前台锁定、目标进程无响应）但启动成功：原因保留给调用方记日志，
        // 否则「点了没反应」这种症状在日志里看不到任何痕迹
        if (error != nullptr)
        {
            *error = activateError;
        }
        return OpenPathResult::Launched;
    }

    // shell 启动失败（关联缺失 / 被策略拦下）时退回默认关联，别让点击彻底没有反应。
    // 回退成功时清空 error：调用方把 error 当作「这次点击有什么异常」记日志，
    // 而这里的 shell 失败原因已经被更宽松的默认关联路径兜住了，与直接启动成功保持一致
    if (QDesktopServices::openUrl(QUrl::fromLocalFile(classified.text)))
    {
        if (error != nullptr)
        {
            error->clear();
        }
        return OpenPathResult::Launched;
    }
    if (error != nullptr)
    {
        *error = launchError.isEmpty() ? activateError : launchError;
    }
    return OpenPathResult::Failed;
}
}  // namespace my_dock::win
