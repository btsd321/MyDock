/**
 * @file   ForegroundScreen.hpp
 * @brief  前台窗口是否铺满屏幕：全屏应用聚焦时 dock 不该贴边滑出。
 *
 * @details
 * `coversScreen()` 是不认识窗口句柄的纯几何判定（可单测），`foregroundCoversScreen()`
 * 负责取前台窗口、排除本进程与桌面外壳窗口，再把窗口矩形交给它。
 *
 * 只要求「铺满该屏」，不要求独占全屏：无边框全屏游戏、全屏视频与幻灯片都算。
 * 窗口矩形优先取 `DWMWA_EXTENDED_FRAME_BOUNDS`：`GetWindowRect` 含不可见的 resize
 * 边框，最大化 / 贴满屏的窗口会比屏幕大一圈，两边口径不一致时判定会飘。
 *
 * @note 坐标口径：屏幕矩形按 `QScreen::geometry()` 传入（原点与原生坐标一致，只有宽高是
 *       逻辑像素），内部按像素比把宽高换算成原生像素，与 `GetWindowRect` 对齐。
 * @note 只在 GUI 线程调用：内部只用查询类 Win32 API，不创建窗口、不改系统状态。
 */
#pragma once

#include <QRect>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief 判断窗口矩形是否铺满屏幕。
 * @param windowRect 窗口矩形（与 @p screenRect 同口径）。
 * @param screenRect 屏幕矩形。
 * @param tolerance 四边各允许的误差（像素），负数按 0 处理。
 * @return 窗口四边都不小于「屏幕边界向内收 tolerance」时返回 true。
 * @note 窗口比屏幕大也算铺满：横跨多屏的应用在同一块屏上同样是全屏。
 */
bool coversScreen(const QRect& windowRect, const QRect& screenRect, qint32 tolerance = 2);

/**
 * @brief 前台窗口是否铺满指定屏幕。
 * @param screenGeometry 屏幕边界（`QScreen::geometry()`）。
 * @param devicePixelRatio 该屏幕的像素比，用于把屏幕宽高换算成原生像素。
 * @param ownProcessId 本进程 PID：它的窗口（dock / 启动台 / 菜单）不参与判定。
 * @param tolerance 四边各允许的误差（原生像素）。
 * @return 前台窗口铺满该屏返回 true；没有前台窗口、前台是本进程 / 桌面 / 任务栏、
 *         或 DWM 标记为 cloaked（隐藏的 UWP 等）时返回 false。
 */
bool foregroundCoversScreen(const QRect& screenGeometry, qreal devicePixelRatio,
                            quintptr ownProcessId, qint32 tolerance = 2);
}  // namespace my_dock::win
