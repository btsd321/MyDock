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

#include "win/shell/ShellLaunch.hpp"

namespace my_dock::win
{
namespace
{
/**
 * @brief 把 ShellExecuteEx 的失败原因转成可读文本。
 * @param result `ShellExecuteExW` 的返回值（失败时为错误码）。
 * @return 形如「启动失败（ShellExecuteEx 错误 2）」的文本。
 */
QString shellErrorText(DWORD result)
{
    switch (result)
    {
        case 0:
            return QStringLiteral("启动失败（ShellExecuteEx 未返回句柄）");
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
            return QStringLiteral("启动失败（ShellExecuteEx 错误 %1）").arg(result);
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

    // 只有直接启动 exe 时才把工作目录设成它的目录：.lnk / 文档交给 shell 自己套用
    QString workingDirectory;
    const QFileInfo info(path);
    if (info.isFile() && info.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) == 0)
    {
        workingDirectory = QDir::toNativeSeparators(info.absolutePath());
    }

    const std::wstring widePath = QDir::toNativeSeparators(path).toStdWString();
    const std::wstring wideDirectory = workingDirectory.toStdWString();

    SHELLEXECUTEINFOW executeInfo{};
    executeInfo.cbSize = sizeof(executeInfo);
    executeInfo.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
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
    if (executeInfo.hProcess != nullptr)
    {
        // 进程句柄只为「能观察启动结果」而拿：这里不需要等待，拿完就关，避免句柄泄漏
        ::CloseHandle(executeInfo.hProcess);
    }
    return true;
}
}  // namespace my_dock::win
