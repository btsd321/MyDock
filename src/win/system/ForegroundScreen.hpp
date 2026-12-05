/**
 * @file   ForegroundScreen.hpp
 * @brief  前台窗口是不是「全屏应用」：全屏应用聚焦时 dock 不该贴边滑出。
 *
 * @details
 * 三层判定，越往下越依赖系统：
 * 1. `coversScreen()`：窗口矩形是否铺满屏幕（纯几何，可单测）；
 * 2. `isFullscreenAppWindow()`：在铺满屏幕的基础上排除「普通最大化窗口」——任务栏自动隐藏
 *    或副屏没开「所有显示器显示任务栏」时，普通窗口最大化后同样铺满整屏，但它不是用户
 *    正在操作的全屏应用（纯逻辑，可单测）；
 * 3. `foregroundIsFullscreenApp()`：取前台窗口、排除本进程与桌面外壳窗口后调用上面两层。
 *
 * 窗口矩形优先取 `DWMWA_EXTENDED_FRAME_BOUNDS`：`GetWindowRect` 含不可见的 resize
 * 边框，最大化 / 贴满屏的窗口会比屏幕大一圈，两边口径不一致时判定会飘。
 *
 * @note 坐标口径：屏幕矩形按 `QScreen::geometry()` 传入（原点与原生坐标一致，只有宽高是
 *       逻辑像素），`nativeScreenRect()` 按像素比把宽高换算成原生像素，与 `GetWindowRect`
 *       对齐。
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
 * @brief 判断窗口是不是全屏应用窗口（铺满屏幕，且不是普通最大化窗口）。
 * @param windowRect 窗口矩形（原生像素）。
 * @param screenRect 屏幕矩形（原生像素）。
 * @param zoomed 窗口是否最大化（`IsZoomed()`）。
 * @param hasCaption 窗口是否带标题栏（`WS_CAPTION`）。
 * @param tolerance 四边各允许的误差（像素）。
 * @return 铺满屏幕、且不是「最大化 + 带标题栏」的普通窗口时返回 true。
 * @note 「最大化 + 有标题栏」是普通窗口的特征；无边框全屏（游戏、视频、幻灯片）通常是不带
 *       标题栏的 popup 窗口，即使最大化也没有标题栏。反过来，只按「最大化」排除会漏掉
 *       窗口化的无边框全屏，只按「有标题栏」排除会漏掉部分带边框的全屏工具。
 */
bool isFullscreenAppWindow(const QRect& windowRect, const QRect& screenRect, bool zoomed,
                           bool hasCaption, qint32 tolerance = 2);

/**
 * @brief 把逻辑屏幕矩形换算成原生像素矩形。
 * @param screenGeometry 屏幕边界（`QScreen::geometry()`）。
 * @param devicePixelRatio 该屏幕的像素比。
 * @return 原生像素矩形（原点不变，宽高乘像素比并四舍五入）；参数无效时返回空矩形。
 * @note Qt 在 Windows 上的屏幕原点就是原生坐标，只有宽高需要换算。
 */
QRect nativeScreenRect(const QRect& screenGeometry, qreal devicePixelRatio);

/**
 * @brief 前台窗口是不是铺满指定屏幕的全屏应用。
 * @param screenGeometry 屏幕边界（`QScreen::geometry()`）。
 * @param devicePixelRatio 该屏幕的像素比。
 * @param ownProcessId 本进程 PID：它的窗口（dock / 启动台 / 菜单）不参与判定。
 * @param tolerance 四边各允许的误差（原生像素）。
 * @return 前台窗口是全屏应用返回 true；没有前台窗口、前台是本进程 / 桌面 / 任务栏、
 *         DWM 标记为 cloaked（隐藏的 UWP 等）或只是普通最大化窗口时返回 false。
 */
bool foregroundIsFullscreenApp(const QRect& screenGeometry, qreal devicePixelRatio,
                               quintptr ownProcessId, qint32 tolerance = 2);
}  // namespace my_dock::win
