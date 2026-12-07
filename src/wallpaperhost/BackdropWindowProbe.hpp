/**
 * @file   BackdropWindowProbe.hpp
 * @brief  独立 GPU 背景窗口：在辅助进程里用 flip-model swapchain 呈现画面并统计呈现节奏。
 *
 * @details
 * 由 `MYDOCK_BACKDROP_WINDOW=1` 开启：在辅助进程里建一个**独立顶层窗口**，用 DXGI
 * flip-model swapchain 呈现一段随帧号变化的纯色，并把呈现节奏每秒写进
 * `%TEMP%\my_dock-perf\backdrop-probe.log`。
 *
 * 窗口属性：`WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW`、鼠标穿透、不置顶、压到 z 序底部，
 * 因此它位于启动台（分层窗口、半透明）之下、桌面之上，且不抢焦点、不进 Alt-Tab。
 *
 * @note 这只用于测量呈现节奏：窗口铺满主屏、内容是一个色块，不参与任何壁纸呈现逻辑。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::wallpaperhost
{
/**
 * @brief 启动背景窗口（幂等）；`MYDOCK_BACKDROP_WINDOW` 未设置时什么也不做。
 * @return 已经有一个窗口线程在跑、或本次成功把线程启动起来返回 true；窗口本身在线程里
 *         异步创建。上一次 `stopBackdropWindowProbe()` 超时放弃了线程时返回 false 且此后
 *         一直返回 false（避免两个线程抢同一批全局状态），日志里会记一次原因。
 */
bool startBackdropWindowProbe();

/// @brief 停止背景窗口并释放资源（未启动时为空操作）。
void stopBackdropWindowProbe();
}  // namespace my_dock::wallpaperhost
