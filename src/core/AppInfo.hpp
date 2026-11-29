/**
 * @file   AppInfo.hpp
 * @brief  应用级常量与版本查询接口。
 *
 * @details
 * 版本号由 CMake 在构建期写入 my_dock/Version.hpp，本文件只做一层类型安全包装，
 * 避免业务代码到处拼接字符串宏。
 *
 * @note 版本号唯一来源是顶层 CMakeLists.txt 的 project(VERSION)，不要在此写死。
 */
#pragma once

#include <QString>

#include "my_dock/Version.hpp"

namespace my_dock::core
{
/// 应用名，用于窗口标题、配置目录与日志分类前缀。
inline constexpr char kAppName[] = "my_dock";

/**
 * @brief 获取应用名。
 * @return 应用名的 QString 副本，供 Qt 接口使用。
 */
inline QString appName()
{
    return QString::fromLatin1(kAppName);
}

/**
 * @brief 获取构建期写入的版本号。
 * @return 形如 "0.1.0" 的版本字符串。
 */
inline QString appVersion()
{
    return QStringLiteral(MYDOCK_VERSION);
}
}  // namespace my_dock::core
