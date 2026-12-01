/**
 * @file   WallpaperProject.hpp
 * @brief  读取创意工坊项目的 `project.json`：类型、主文件与预览图。
 *
 * @details `type` 字段缺失、不是字符串或为空时按主文件扩展名推断（`.mp4/.webm/...` → video，
 *          `.html` → web，其余 → scene），与 dsh-wallpaper-engine 的推断口径一致；
 *          `type` 是非空但不认识的值（如 `preset`）时按 scene 处理，不参与扩展名推断。
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <optional>

namespace my_dock::wallpaper::source
{
/**
 * @brief 项目类型。
 */
enum class ProjectType : qint32
{
    Scene = 0,       ///< 场景（scene.pkg 或松散 scene.json）
    Video = 1,       ///< 视频
    Web = 2,         ///< 网页（不支持渲染，回退系统壁纸）
    Application = 3  ///< 外部程序（不支持，回退系统壁纸）
};

/**
 * @brief 解析后的项目描述。
 */
struct WallpaperProject
{
    ProjectType type{ProjectType::Scene};  ///< 类型
    QString title;                         ///< 标题
    QString file;                          ///< 主文件名（相对项目目录）
    QString preview;                       ///< 预览图文件名（相对项目目录），可能为空
};

/**
 * @brief 解析 `project.json`。
 * @param json 文件字节。
 * @param error 失败原因，可为 nullptr。
 * @return 项目描述；JSON 无效，或 `file` 缺失 / 不是非空字符串时返回 `nullopt`。
 */
std::optional<WallpaperProject> parseWallpaperProject(const QByteArray& json, QString* error);
}  // namespace my_dock::wallpaper::source
