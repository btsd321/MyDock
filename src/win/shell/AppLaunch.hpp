/**
 * @file   AppLaunch.hpp
 * @brief  「打开一个条目」的统一入口：应用已在运行就前置它的窗口，否则启动。
 *
 * @details
 * Windows 上点任务栏图标是「切换到已有窗口」而不是再开一个。dock 与启动台原来直接
 * `QDesktopServices::openUrl()`（一次 ShellExecute），目标应用已在运行时什么也不会发生：
 * 第二实例转发给主实例后自行退出，主实例的窗口不一定被前置，用户看到的就是「点了没反应」。
 *
 * 这里把顺序固定成：**先找同路径的已运行窗口并前置；找不到或前置失败才启动**。
 * - 只对「应用程序」做这套判定（`.exe`，以及解析后是 `.exe` 的 `.lnk`）：文档、文件夹、
 *   `shell:` 命名空间还是一次性交给 shell，避免把「打开文档」变成「切到某个无关窗口」；
 * - 本地路径以外的目标返回 `NotLocal`，由调用方保持原来的 `QDesktopServices` 路径
 *   （`shell:MyComputerFolder`、`ms-settings:`、URL 等）。
 *
 * @note 纯判定部分（`findWindowForPathKey`、路径键归一）可单测；窗口前置与启动是 Win32 调用。
 */
#pragma once

#include <QString>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief `openPathPreferRunning()` 的处理结果。
 */
enum class OpenPathResult : qint32
{
    NotLocal = 0,  ///< 不是本地路径：调用方照旧交给 QDesktopServices / ShellExecute
    Activated = 1, ///< 命中了已运行应用的窗口并已前置
    Launched = 2,  ///< 已通过 shell 启动
    Failed = 3     ///< 启动失败（原因在 error 里）
};

/**
 * @brief 打开一个目标：已在运行则前置窗口，否则启动。
 * @param target 目标字符串（可能是本地路径、`shell:` 命名空间、URL）。
 * @param error 失败原因，可为 nullptr。
 * @return 处理结果；`NotLocal` 表示调用方应回退到自己的打开方式。
 */
OpenPathResult openPathPreferRunning(const QString& target, QString* error);
}  // namespace my_dock::win
