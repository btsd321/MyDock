/**
 * @file   AppLaunch.hpp
 * @brief  「打开一个条目」的统一入口：应用已在运行就前置它的窗口，否则启动。
 *
 * @details
 * Windows 上点任务栏图标是「切换到已有窗口」而不是再开一个。对「第二实例转发后自行退出」的
 * 程序，直接 `ShellExecute` 的结果是主窗口不被前置，用户看到的就是「点了没反应」。
 *
 * 处理顺序固定成：**先找同一应用的已运行窗口并前置；找不到或前置失败才启动**。
 * - 只有本地绝对路径进入这套流程；`.exe`（以及解析后是 `.exe` 的 `.lnk`）参与「是否已运行」
 *   的判定，文档、文件夹、`shell:` 命名空间交给 shell 启动，避免把「打开文档」变成
 *   「切到某个无关窗口」；
 * - 目标分类是**词法**的（`core::analyzeLaunchTarget()`），不对目标做 stat：
 *   离线 UNC 共享或未就绪的可移动盘不会在点击时卡住；
 * - shell 启动失败（关联缺失、被策略拦下）时退回系统默认关联，仍失败才算 `Failed`；
 * - 非本地目标（`shell:` / `ms-settings:` / URL）返回 `NotLocal`，由调用方按原方式打开。
 *
 * @note 判定部分的窗口查找与路径键归一是纯逻辑（`findWindowForTargetKey`），可单测；
 *       窗口前置与启动是 Win32 / shell 调用。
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
    NotLocal = 0,   ///< 不是本地路径：调用方照旧交给 QDesktopServices / ShellExecute
    Activated = 1,  ///< 命中了已运行应用的窗口并已前置
    Launched = 2,   ///< 已启动（含「前置失败但启动成功」）或已交由系统默认关联打开
    Failed = 3      ///< 启动与默认关联都失败（原因在 error 里）
};

/**
 * @brief 打开一个目标：已在运行则前置窗口，否则启动。
 * @param target 目标字符串（可能是本地路径、`shell:` 命名空间、URL）。
 * @param error 可读原因，可为 nullptr。返回 `Launched` 时这里可能是「前置被拒」的原因
 *              （启动成功但没切过去），调用方按需记日志。
 * @return 处理结果；`NotLocal` 表示调用方应回退到自己的打开方式。
 */
OpenPathResult openPathPreferRunning(const QString& target, QString* error);
}  // namespace my_dock::win
