/**
 * @file   SessionPipeName.hpp
 * @brief  按「用户名 + 会话号」生成命名管道名。
 *
 * @details
 * dock 与辅助进程各自独立计算管道名，必须得到同一个字符串，因此规则只此一处：
 * `<前缀>-<用户名>-<会话号>`。用户名取环境变量 `USERNAME`（dock 拉起子进程时环境被继承，
 * 两端必然相同），缺失时退回 `USERPROFILE` 目录名，最后退回 `user`；会话号取
 * `ProcessIdToSessionId`，失败时退回 `WTSGetActiveConsoleSessionId`，最后退回 `0`。
 * 两条降级链互不相干，任何时候都能算出确定的名字。
 *
 * @note 只依赖 QtCore 与 kernel32；同一用户的不同会话（远程桌面）各自一个管道。
 */

#pragma once

#include <QString>
#include <QStringView>

namespace my_dock::ipc
{
/**
 * @brief 取当前用户名（用于管道名）。
 * @return 环境变量 `USERNAME`；缺失时退回 `USERPROFILE` 目录名，最后退回 `user`。
 */
QString currentUserName();

/**
 * @brief 取当前进程所在的会话号（用于管道名）。
 * @return 十进制会话号字符串；`ProcessIdToSessionId` 失败时退回
 *         `WTSGetActiveConsoleSessionId()`，都失败时退回 `0`。
 */
QString currentSessionId();

/**
 * @brief 计算带会话范围的管道名。
 * @param prefix 管道名前缀，例如 `my_dock-widgets`。
 * @return `<前缀>-<用户名>-<会话号>`。
 */
QString sessionScopedPipeName(QStringView prefix);
}  // namespace my_dock::ipc
