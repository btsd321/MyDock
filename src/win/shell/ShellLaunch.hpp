/**
 * @file   ShellLaunch.hpp
 * @brief  用 ShellExecuteEx 启动本地路径：可拿到返回码、可指定工作目录。
 *
 * @details
 * `QDesktopServices::openUrl()` 背后也是一次 ShellExecute，但它只回一个 bool，失败原因
 * （找不到文件、没有关联程序、被策略拦截）全部丢失，排查「点了没反应」时没有任何线索。
 * 这里直接用 `ShellExecuteExW`：
 * - `SEE_MASK_NOCLOSEPROCESS`：拿到进程句柄，能关掉并（需要时）观察启动结果；
 * - `SEE_MASK_FLAG_NO_UI`：不弹系统错误框，失败原因由 `error` 交给调用方记日志；
 * - `lpDirectory` 显式给 exe 所在目录：部分应用按工作目录找资源，缺了会静默退出。
 *
 * @note 只处理本地路径。`shell:` 命名空间、URL 等仍应由调用方交给 `QDesktopServices`。
 */
#pragma once

#include <QString>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief 启动一个本地路径（exe / 文档 / 文件夹 / 快捷方式）。
 * @param path 本地路径（绝对路径或 shell 可解析的相对路径）。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；`ShellExecuteExW` 失败时返回 false 并写入可读原因。
 * @note 对 `.lnk` / 文档，参数与工作目录由 shell 按快捷方式 / 文件关联自己套用；
 *       只有直接启动 exe 时本函数才把工作目录设成 exe 所在目录。
 */
bool shellLaunchPath(const QString& path, QString* error);
}  // namespace my_dock::win
