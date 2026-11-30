/**
 * @file   WallpaperEngineConfig.hpp
 * @brief  读取 Wallpaper Engine 的 `config.json`，得到每个显示器当前选中的壁纸。
 *
 * @details
 * 结构（本机实测，并与 dsh-wallpaper-engine 的 `lib/wallpaper-scan.js` 对照）：
 * `{ "<用户名>": { "general": { "wallpaperconfig": { "selectedwallpapers":
 *     { "Monitor0": { "file": "<项目文件绝对路径>", "playlist": {...} }, ... } } } } }`
 * - 多个用户名并存时（换过 Windows 用户名），优先取与当前用户名相同的那一份，
 *   否则取第一份带 `selectedwallpapers` 的；
 * - `file` 指向项目里的主文件（`scene.pkg` / `xxx.mp4` / `index.html`），项目目录是它的父目录。
 *
 * @note
 * - 播放列表自动切换时 `config.json` 不更新（已知限制），这里读到的是最后一次手动选择。
 * - 解析失败不抛：返回空列表并写 error。
 */
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <optional>

namespace my_dock::wallpaper::source
{
/**
 * @brief 一个显示器上选中的壁纸。
 */
struct SelectedWallpaper
{
    QString monitorKey;    ///< 显示器键，如 `Monitor0`
    QString file;          ///< 主文件绝对路径（正斜杠原样保留）
    QString playlistName;  ///< 正在使用的播放列表名；没有为空
};

/**
 * @brief 解析 `config.json` 的选中壁纸。
 * @param json 文件字节。
 * @param preferredUser 优先匹配的用户名（通常是当前 Windows 用户名），可为空。
 * @param error 失败原因，可为 nullptr。
 * @return 各显示器的选中项（按显示器键的数字序）；没有任何选中项时返回空列表。
 */
QList<SelectedWallpaper> parseSelectedWallpapers(const QByteArray& json,
                                                 const QString& preferredUser, QString* error);

/**
 * @brief 按显示器序号取选中项（拿不准时回退到 Monitor0）。
 * @param selections `parseSelectedWallpapers()` 的结果。
 * @param monitorIndex Windows 显示器枚举顺序里的序号。
 * @return 对应的 `MonitorN`；不存在时回退 `Monitor0`；都没有返回 `nullopt`。
 */
std::optional<SelectedWallpaper> selectionForMonitor(const QList<SelectedWallpaper>& selections,
                                                     qint32 monitorIndex);
}  // namespace my_dock::wallpaper::source
