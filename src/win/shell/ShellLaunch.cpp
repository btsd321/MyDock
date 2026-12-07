/**
 * @file   ShellLaunch.cpp
 * @brief  ShellLaunch 的实现：ShellExecuteExW + 工作目录 + 可读失败原因。
 */
#include <QDir>
#include <QFileInfo>
#include <QString>

// clang-format off
// windows.h 必须先于 shellapi.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include <string>

#include "win/shell/ShellLaunch.hpp"

namespace my_dock::win
{
namespace
{
/**
 * @brief 把 `ShellExecuteExW` 失败后的错误码转成可读文本。
 * @param errorCode 失败后 `::GetLastError()` 的取值（0 表示系统没给具体原因）。
 * @return 形如「启动失败（ShellExecuteEx 错误 2）」的文本。
 */
QString shellErrorText(DWORD errorCode)
{
    switch (errorCode)
    {
        case 0:
            return QStringLiteral("启动失败（系统未给出原因）");
        case ERROR_FILE_NOT_FOUND:
            return QStringLiteral("启动失败：找不到文件或关联程序");
        case ERROR_PATH_NOT_FOUND:
            return QStringLiteral("启动失败：路径不存在");
        case ERROR_ACCESS_DENIED:
            return QStringLiteral("启动失败：拒绝访问（可能需要管理员权限）");
        case SE_ERR_ASSOCINCOMPLETE:
            return QStringLiteral("启动失败：文件关联不完整");
        case SE_ERR_NOASSOC:
            return QStringLiteral("启动失败：没有打开该类型文件的程序");
        case SE_ERR_OOM:
            return QStringLiteral("启动失败：内存不足");
        default:
            return QStringLiteral("启动失败（ShellExecuteEx 错误 %1）").arg(errorCode);
    }
}
}  // namespace

bool shellLaunchPath(const QString& path, QString* error)
{
    if (path.isEmpty())
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("目标为空");
        }
        return false;
    }

    // 只有直接启动 exe 时才把工作目录设成它的目录：.lnk / 文档交给 shell 自己套用。
    // 判定顺序是先按后缀做词法筛选（QFileInfo::suffix() 不碰文件系统），只有 exe 目标才 stat。
    // UNC（含 \\?\ 长路径）目标完全跳过 stat：对 \\server\share 的一次 stat 可能因网络重连
    // 阻塞几百毫秒到数秒，而这段代码跑在 GUI 线程；代价是这类 exe 拿不到「工作目录 = 所在
    // 目录」的便利，交给 ShellExecuteEx 的默认行为，用户可见结果不变。
    QString workingDirectory;
    const bool remotePath = path.startsWith(QStringLiteral(R"(\\)"));
    if (!remotePath)
    {
        const QFileInfo info(path);
        if (info.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) == 0 && info.isFile())
        {
            workingDirectory = QDir::toNativeSeparators(info.absolutePath());
        }
    }

    const std::wstring widePath = QDir::toNativeSeparators(path).toStdWString();
    const std::wstring wideDirectory = workingDirectory.toStdWString();

    SHELLEXECUTEINFOW executeInfo{};
    executeInfo.cbSize = sizeof(executeInfo);
    // 不要 SEE_MASK_NOCLOSEPROCESS：这里不观察启动结果，拿到句柄也只能立刻关掉
    executeInfo.fMask = SEE_MASK_FLAG_NO_UI;
    executeInfo.lpVerb = L"open";
    executeInfo.lpFile = widePath.c_str();
    executeInfo.lpDirectory = wideDirectory.empty() ? nullptr : wideDirectory.c_str();
    executeInfo.nShow = SW_SHOWNORMAL;

    if (::ShellExecuteExW(&executeInfo) == FALSE)
    {
        if (error != nullptr)
        {
            *error = shellErrorText(::GetLastError());
        }
        return false;
    }
    return true;
}
}  // namespace my_dock::win
