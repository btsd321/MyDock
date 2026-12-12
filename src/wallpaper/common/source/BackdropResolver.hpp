/**
 * @file   BackdropResolver.hpp
 * @brief  启动台背景来源判定：按显式偏好解析系统壁纸 / Wallpaper Engine / 指定图片。
 *
 * @details
 * 判定逻辑只依赖注入的探测函数（`BackdropProbes`），不直接碰注册表、进程与文件系统，
 * 因此可以在单测里用假实现覆盖每一级回退：
 * 1. `SystemWallpaper`：系统壁纸路径存在 → `ImageSource`（`origin = System`）；
 * 2. `WallpaperEngine`：WE 在运行、读到当前显示器的选中项、项目类型受支持 →
 *    video → `VideoSource`；scene → `SceneSource`；失败回退系统壁纸；
 * 3. `CustomImage`：设置里有自定义背景路径且文件存在 → `ImageSource`
 *    （`origin = Custom`）；失败回退 WE → 系统；
 * 4. 全都没有 → `nullopt`，启动台用深色渐变或纯色兜底。
 *
 * @note 生产用的探测函数由 `win::makeBackdropProbes()` 等组装（见
 *       `win/system/WallpaperEngineProbe.hpp`），本头不依赖 Win32。
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <functional>
#include <optional>

#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaper
{
/**
 * @brief 启动台背景来源的显式偏好。
 *
 * @details 由界面设置显式给出偏好：
 *          - `SystemWallpaper`：只解析 Windows 当前桌面壁纸；
 *          - `WallpaperEngine`：Wallpaper Engine 当前壁纸，失败回退系统壁纸；
 *          - `CustomImage`：自定义图片，失败回退 WE 再回退系统壁纸。
 */
enum class BackdropPreference : qint32
{
    SystemWallpaper = 0,  ///< 只要系统壁纸
    WallpaperEngine = 1,  ///< WE 当前壁纸优先，失败回退系统
    CustomImage = 2,      ///< 自定义图片优先，失败回退 WE → 系统
};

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
    BackdropPreference preference{BackdropPreference::SystemWallpaper};  ///< 来源偏好
    QString customPath;      ///< 自定义背景路径；仅 CustomImage 使用
    qint32 monitorIndex{0};  ///< 启动台所在显示器在 Windows 枚举顺序里的序号
};

/**
 * @brief 按显式偏好判定背景来源。
 * @param request 判定输入。
 * @param probes 外部事实。缺失的函数对象按「不可用」处理。
 * @param diagnostics 可选：写入逐级判定的说明（只用于日志）。
 * @return 选中的壁纸描述；全部不可用返回 `nullopt`。
 */
std::optional<WallpaperDescriptor> resolveBackdrop(const BackdropRequest& request,
                                                   const BackdropProbes& probes,
                                                   QString* diagnostics);
}  // namespace my_dock::wallpaper
