/**
 * @file   WallpaperEngineProbe.hpp
 * @brief  Wallpaper Engine 的 Win32 探测：安装目录、壁纸进程是否在运行、显示器序号。
 *
 * @details
 * - 安装目录：`HKCU\Software\WallpaperEngine` 的 `installPath`（通常是 wallpaper32/64.exe
 *   的完整路径，取父目录；直接写安装目录的版本也接受）。值缺失或目录不像安装时退回
 *   `HKCU\Software\Valve\Steam` 的 `SteamPath` 加 `steamapps/common/wallpaper_engine`，
 *   两次探测都失败返回空串；
 * - 是否在运行：枚举进程，看有没有 `wallpaper32.exe` / `wallpaper64.exe`（只读进程名，
 *   不打开进程句柄）；
 * - 显示器序号：按 `EnumDisplayMonitors` 的顺序找到包含给定点的显示器，作为 WE
 *   `MonitorN` 的 N（按枚举顺序对应，找不到时用 0）。
 * `makeBackdropProbes()` 把这些与系统壁纸、文件读取组装成 `wallpaper::BackdropProbes`。
 *
 * @note 头文件不暴露 windows.h。
 */
#pragma once

#include <QPoint>
#include <QString>
#include <QtGlobal>

#include "wallpaper/common/source/BackdropResolver.hpp"

namespace my_dock::win
{
/**
 * @brief 读取 Wallpaper Engine 安装目录。
 * @return 目录绝对路径；注册表值与 Steam 默认库都探测不到返回空串。
 */
QString wallpaperEngineInstallDir();

/**
 * @brief 判断 Wallpaper Engine 壁纸进程是否在运行。
 * @return 找到 wallpaper32.exe 或 wallpaper64.exe 返回 true。
 */
bool isWallpaperEngineRunning();

/**
 * @brief 取包含给定点的显示器在枚举顺序里的序号。
 * @param globalPoint 全局坐标（物理像素）。
 * @return 序号；找不到返回 0。
 */
qint32 monitorIndexAt(const QPoint& globalPoint);

/**
 * @brief 组装生产用的背景探测函数。
 * @return 全部函数对象都已填好的探测集。
 */
wallpaper::BackdropProbes makeBackdropProbes();
}  // namespace my_dock::win
