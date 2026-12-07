/**
 * @file   BackdropFrameRate.hpp
 * @brief  按显示器刷新率选背景出帧率：让刷新率成为帧率的整数倍（周期数允许 1% 容差）。
 *
 * @details
 * 视频壁纸的帧率如果与刷新率不成整数比，每帧在屏时长就会在「N 个刷新周期」和「N+1 个」
 * 之间来回跳 —— 肉眼看到的就是「微微一顿」。成熟播放器的做法都是让两者成整数比：
 * Kodi 直接把显示器刷新率切成视频帧率的整数倍，mpv 用 `--video-sync=display-resample`
 * 按刷新率反推时间轴。
 *
 * 本模块只做这层算术：给定「用户设的帧率上限」和「显示器刷新率」，挑一个不超过上限、
 * 且与刷新率成整数比（一个视频帧占整数个刷新周期）的帧率 —— 120Hz 下 30/40/60 都是合法值，
 * 144Hz 下 24/36/48。判据落在周期数上并留 1% 容差：驱动上报的刷新率常带小数
 * （59.94 / 119.88），按整数频率判定会把它们全部排除。
 *
 * @note 只依赖 QtCore；`refreshHz` 非有限值、`<= 1` 或超过 `kMaxDisplayRefreshHz` 时
 *       视为「没有刷新率信息」，原样返回上限。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::wallpaper
{
/// 允许的最低出帧率：再低就不如直接换成静态图。
inline constexpr qint32 kMinBackdropFps = 15;

/**
 * @brief 选一个「不超过上限、且与刷新率成整数比」的帧率。
 * @param maxFps 用户设的帧率上限（会被钳制到至少 1）。
 * @param refreshHz 显示器刷新率（Hz）；查询不到时传 0（或任何 <= 1 的值）。
 * @return 选定帧率；找不到合法值时返回钳制后的 `maxFps`（至少 1）。
 * @note 「整数比」按周期数判定，允许 0.01 个周期的误差（约 1%）：驱动上报的 59.94 / 119.88
 *       因此照样能取到 30 / 60，而 144Hz 上 29fps 那种差 0.7% 的组合仍然会被排除。
 * @note 优先取最接近上限的那个；若最接近的低于 `kMinBackdropFps`，则退而取上限本身
 *       （宁可轻微不整除，也不把画面降到看不下去的低帧率）。
 */
qint32 chooseBackdropFps(qint32 maxFps, qreal refreshHz);

/**
 * @brief 该帧率对应几个刷新周期。
 * @param fps 出帧率。
 * @param refreshHz 显示器刷新率。
 * @return 每个视频帧占用的刷新周期数（至少 1）；周期数与整数相差超过 0.01 个周期、
 *         或刷新率无效时返回 0。
 * @note dock 用它把「每 n 次合成刷新一次」的节拍定下来。
 */
qint32 refreshPeriodsFor(qint32 fps, qreal refreshHz);
}  // namespace my_dock::wallpaper
