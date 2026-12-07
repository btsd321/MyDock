/**
 * @file   BackdropWindowProbe.hpp
 * @brief  G5 穿刺：独立 GPU 背景窗口（flip-model swapchain）的可行性验证。
 *
 * @details
 * 只用于 `MYDOCK_BACKDROP_WINDOW=1` 的穿刺分支：在辅助进程里建一个**独立顶层窗口**，
 * 用 DXGI flip-model swapchain 逐帧 present 一段动画，验证四件事：
 * 1. 启动台（分层窗口、半透明）之上能看到这个窗口的内容；
 * 2. z 序可以把窗口稳定放在启动台之下、桌面之上；
 * 3. 不抢焦点、不进 Alt-Tab（`WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW`）、鼠标穿透；
 * 4. 4K 下 60fps present 的节奏与 CPU 占用。
 *
 * @note 这不是产品代码：窗口位置、z 序、隐藏时机都写死在穿刺路径里，验证完即弃。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::wallpaperhost
{
/**
 * @brief 启动穿刺窗口（幂等）；`MYDOCK_BACKDROP_WINDOW` 未设置时什么也不做。
 * @return 真正创建了窗口返回 true。
 */
bool startBackdropWindowProbe();

/// @brief 停止穿刺窗口并释放资源（未启动时为空操作）。
void stopBackdropWindowProbe();
}  // namespace my_dock::wallpaperhost
