/**
 * @file   PlatformPlugin.hpp
 * @brief  发布包里三个可执行文件的 Qt 平台插件选择：默认用自编译的 `windowsdcomp`。
 *
 * @details
 * 发布包只带自编译的 `platforms/qwindowsdcomp.dll`（不带 stock `qwindows.dll`），
 * 因此每个构造 `QApplication` / `QGuiApplication` 的入口都要在构造前把平台指到它。
 * 优先级：命令行 `-platform` > 已有的 `QT_QPA_PLATFORM` > 本函数的选择 > Qt 默认。
 */
#pragma once

namespace my_dock::win
{
/**
 * @brief 未显式指定平台时，把 `QT_QPA_PLATFORM` 指向自编译的 `windowsdcomp`。
 * @param argc 命令行参数个数。
 * @param argv 命令行参数数组。
 * @return 设置了环境变量返回 true；返回 true 时调用方必须在构造完 Q*Application 后
 *         调用 clearDefaultPlatformPlugin()，避免子进程继承该变量。
 */
bool selectDefaultPlatformPlugin(int argc, char* argv[]);

/// @brief 清除 selectDefaultPlatformPlugin() 设置的环境变量。
void clearDefaultPlatformPlugin();

/**
 * @brief 可执行文件旁边是否装了我们自编译的 `windowsdcomp` 平台插件。
 * @return 插件 DLL 存在返回 true。
 * @note 在 Q*Application 构造前调用，此时没有应用实例，所以不能用
 *       QCoreApplication::applicationDirPath()，这里直接问 Win32 要模块路径。
 */
bool dcompPlatformPluginAvailable();
}  // namespace my_dock::win
