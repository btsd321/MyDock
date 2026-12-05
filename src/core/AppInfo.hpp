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

#include <QCoreApplication>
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

/**
 * @brief 把应用名、组织名与版本号写到 QCoreApplication。
 * @note 每个进程入口（dock / 小部件宿主 / 壁纸宿主）都要在构造 QCoreApplication 之后
 *       调用一次。组织名与进程名一致，`QStandardPaths` 的配置目录因此固定落在
 *       `%LOCALAPPDATA%/my_dock` 下；三行设置只此一份，避免入口各写一遍。
 */
inline void applyApplicationMetadata()
{
    QCoreApplication::setApplicationName(appName());
    QCoreApplication::setOrganizationName(appName());
    QCoreApplication::setApplicationVersion(appVersion());
}
}  // namespace my_dock::core
