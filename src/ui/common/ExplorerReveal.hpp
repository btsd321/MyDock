/**
 * @file   ExplorerReveal.hpp
 * @brief  「打开文件位置」的唯一实现：在资源管理器里定位并选中一个本地路径。
 *
 * @details
 * dock 的列表菜单与启动台的右键菜单都要做同一件事，而判据（只接受本地绝对路径）
 * 与调用方式（`explorer.exe /select,<path>`、不等待进程退出）很容易在两处各写一遍后漂移。
 * 这里收成一个 header-only 的自由函数：调用方只关心「能不能定位」与「失败了记日志」。
 *
 * @note 判据与启动/定位共用的 `core::analyzeLaunchTarget()`：URI（http / steam / mailto）
 *       一律返回 false，由调用方决定置灰还是提示。
 * @note 目标不存在时资源管理器只会停在「文档」目录，属于系统行为，这里不额外报错。
 * @note 不等待进程结束（`startDetached`）：资源管理器是常驻进程，等它退出会挂住 GUI。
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
}  // namespace my_dock::ui
