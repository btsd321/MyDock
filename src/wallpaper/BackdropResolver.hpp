/**
 * @file   BackdropResolver.hpp
 * @brief  启动台背景来源的优先级判定：自定义路径 > Wallpaper Engine 当前壁纸 > 系统壁纸。
 *
 * @details
 * 判定逻辑只依赖注入的探测函数（`BackdropProbes`），不直接碰注册表、进程与文件系统，
 * 因此可以在单测里用假实现覆盖每一级回退：
 * 1. 设置里有自定义背景路径且文件存在 → `ImageSource`（`origin = Custom`）；
 * 2. Wallpaper Engine 在运行、读到当前显示器的选中项、项目类型受支持 →
 *    video → `VideoSource`；scene → `SceneSource`；
 *    web / application / 读不到 → 继续往下；
 * 3. 系统壁纸路径存在 → `ImageSource`（`origin = System`）；
 * 4. 全都没有 → `nullopt`，启动台用深色渐变兜底。
 *
 * @note 生产用的探测函数由 `win::makeBackdropProbes()` 等组装（见
 *       `win/system/WallpaperEngineProbe.hpp`），本头不依赖 Win32。
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <functional>
#include <optional>

#include "wallpaper/WallpaperTypes.hpp"

namespace my_dock::wallpaper
{
/**
 * @brief 判定所需的外部事实（全部可注入）。
 */
struct BackdropProbes
{
    /// WE 安装目录（含 config.json 与 assets/）；未安装返回空串。
    std::function<QString()> wallpaperEngineInstallDir;
    /// WE 壁纸进程（wallpaper32/64.exe）是否在运行。
    std::function<bool()> wallpaperEngineRunning;
    /// 读文件字节：最多读 `format::kMaxJsonDocumentBytes + 1` 字节（多读的一个字节让解析器
    /// 判定超限，超大文件不会被整块读进内存）；打不开返回 `nullopt`。用于 config.json /
    /// project.json。
    std::function<std::optional<QByteArray>(const QString& path)> readFile;
    /// 文件是否存在且是普通文件。
    std::function<bool(const QString& path)> isFile;
    /// 系统桌面壁纸路径；没有返回空串。
    std::function<QString()> systemWallpaperPath;
    /// 当前 Windows 用户名（config.json 多用户段的优先匹配）。
    std::function<QString()> currentUserName;
};

/**
 * @brief 一次判定的输入。
 */
struct BackdropRequest
{
    QString customPath;      ///< 启动台设置里的自定义背景路径；空表示未设置
    qint32 monitorIndex{0};  ///< 启动台所在显示器在 Windows 枚举顺序里的序号
};

/**
 * @brief 按优先级判定背景来源。
 * @param request 判定输入。
 * @param probes 外部事实。缺失的函数对象按「不可用」处理。
 * @param diagnostics 可选：写入逐级判定的说明（只用于日志）。
 * @return 选中的壁纸描述；全部不可用返回 `nullopt`。
 */
std::optional<WallpaperDescriptor> resolveBackdrop(const BackdropRequest& request,
                                                   const BackdropProbes& probes,
                                                   QString* diagnostics);
}  // namespace my_dock::wallpaper
