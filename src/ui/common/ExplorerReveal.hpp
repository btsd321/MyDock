/**
 * @file   ExplorerReveal.hpp
 * @brief  资源管理器打开本地路径的共用实现：定位并选中，或直接打开目录内容。
 *
 * @details
 * dock 的列表菜单、启动台右键菜单与 Dock 设置的「打开数据目录」都要落到资源管理器，
 * 而判据（只接受本地绝对路径）与调用方式（`explorer.exe`、不等待进程退出）很容易在
 * 多处各写一遍后漂移。这里收成 header-only 的自由函数：调用方只关心「能不能打开」
 * 与「失败了记日志」。
 *
 * - `revealInExplorer()`：定位并选中目标（`explorer.exe /select,<path>`）；
 * - `openFolderInExplorer()`：打开目录内容（`explorer.exe <path>`）。
 *
 * @note 判据与启动/定位共用的 `core::analyzeLaunchTarget()`：URI（http / steam / mailto）
 *       一律返回 false，由调用方决定置灰还是提示。
 * @note 目标不存在时资源管理器只会停在「文档」目录，属于系统行为，这里不额外报错。
 * @note 不等待进程结束（`startDetached`）：资源管理器是常驻进程，等它退出会挂住 GUI。
 * @note 不用 `QDesktopServices::openUrl()` 打开目录：它的 ShellExecute 链在资源管理器
 *       DDE 无响应时会返回「成功」却不创建窗口，表现为点了没反应。
 */
#pragma once

#include <QFileInfo>
#include <QProcess>
#include <QString>
#include <QStringList>

#include "core/LaunchTarget.hpp"
#include "core/PathText.hpp"

namespace my_dock::ui
{
/**
 * @brief 在资源管理器里定位并选中一个本地文件 / 文件夹。
 * @param target 启动目标：本地绝对路径或 URI。
 * @return 真的发起了 explorer 返回 true；URI、相对路径或启动失败返回 false。
 */
inline bool revealInExplorer(const QString& target)
{
    if (core::analyzeLaunchTarget(target).kind != core::LaunchTargetKind::LocalPath)
    {
        return false;
    }
    const QString nativePath = core::toUserPath(QFileInfo(target).absoluteFilePath());
    return QProcess::startDetached(QStringLiteral("explorer.exe"),
                                   QStringList{QStringLiteral("/select,"), nativePath});
}

/**
 * @brief 在资源管理器里打开一个本地文件夹的内容。
 * @param target 文件夹的本地绝对路径（调用方负责先确保目录存在）。
 * @return 真的发起了 explorer 返回 true；URI、相对路径、不是目录或启动失败返回 false。
 */
inline bool openFolderInExplorer(const QString& target)
{
    if (core::analyzeLaunchTarget(target).kind != core::LaunchTargetKind::LocalPath)
    {
        return false;
    }
    const QFileInfo info(target);
    if (!info.isDir())
    {
        return false;
    }
    const QString nativePath = core::toUserPath(info.absoluteFilePath());
    return QProcess::startDetached(QStringLiteral("explorer.exe"), QStringList{nativePath});
}
}  // namespace my_dock::ui
