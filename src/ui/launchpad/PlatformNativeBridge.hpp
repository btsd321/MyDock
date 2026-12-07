/**
 * @file   PlatformNativeBridge.hpp
 * @brief  取平台插件暴露的 native resource 的转接层（隔离 Qt 的 qpa 私有头）。
 *
 * @details
 * `QPlatformNativeInterface` 定义在 QtGui 的私有包含目录下（`qpa/`），而我们的测试目标
 * 直接重编 `LaunchPadWindow.cpp`、不带那个包含路径。因此把这一步隔离到只属于
 * `my_dock_ui` 的转接层里，调用点只需要一个 `void*`。
 */
#pragma once

class QWindow;

namespace my_dock::ui
{
/**
 * @brief 取窗口的 native resource。
 * @param qwindow 目标窗口；nullptr 时返回 nullptr。
 * @param name 资源名，例如 `dcompvideovisual`。
 * @return 资源指针；平台不支持、窗口为空或名字无效时返回 nullptr。
 */
void* platformWindowResource(QWindow* qwindow, const char* name);
}  // namespace my_dock::ui
