/**
 * @file   EmbeddedVideo.hpp
 * @brief  从 Wallpaper Engine 场景里取出作者内嵌的 MP4（TEXB0004 视频纹理）并写入缓存目录。
 *
 * @details
 * 场景里的视频纹理是一个 `.tex`，`TexFile::isVideoMp4` 为 true，`embeddedVideo` 是 MP4 原始字节。
 * 查找规则：
 * - 打包场景（`pkgPath` 非空）：在 scene.pkg 的条目里找 `.tex`；
 * - 松散目录：在 `projectDir` 下递归找 `.tex`；
 * - 只检查体积最大的 `kMaxEmbeddedVideoCandidates` 个候选（视频纹理通常是场景里最大的纹理），
 *   解析失败的候选直接跳过；
 * - 取第一个带内嵌 MP4 的候选，按内容哈希命名写进缓存目录，同名文件已存在且大小一致时直接复用；
 *   缓存目录只保留最近使用的 `kMaxCachedVideos` 个文件。
 *
 * @note 场景内容来自创意工坊，视为不可信：条目大小与数量的上限由格式层（`FormatLimits.hpp`）把关。
 */
#pragma once

#include <QString>
#include <QtGlobal>
#include <optional>

#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaperhost
{
/// 参与检查的 `.tex` 候选个数上限。
inline constexpr qint32 kMaxEmbeddedVideoCandidates = 8;

/// 缓存目录里保留的视频文件个数上限。
inline constexpr qint32 kMaxCachedVideos = 4;

/**
 * @brief 取出场景里的内嵌视频。
 * @param source 场景来源。
 * @param cacheDir 缓存目录（不存在时创建）。
 * @param diagnostics 可选：写入查找过程的说明（只用于日志）。
 * @return 写好的 MP4 绝对路径；场景没有内嵌视频或写缓存失败时返回 `nullopt`。
 */
std::optional<QString> extractEmbeddedVideo(const wallpaper::SceneSource& source,
                                            const QString& cacheDir, QString* diagnostics);
}  // namespace my_dock::wallpaperhost
