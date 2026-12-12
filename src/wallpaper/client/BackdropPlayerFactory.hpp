/**
 * @file   BackdropPlayerFactory.hpp
 * @brief  按壁纸描述创建背景播放器：静态图片在 dock 进程内解码，视频 / 场景交给辅助进程。
 *
 * @details 用 `std::visit` 分派：
 * - `ImageSource` → `StaticImagePlayer`；
 * - `VideoSource` / `SceneSource` → `RemoteBackdropPlayer`（需要辅助进程链路）。
 * 新增来源类型时漏写分支会编译失败。
 *
 * @note 只在 GUI 线程调用；本函数不拉起进程，播放器 `start()` 时才懒启动。
 */
#pragma once

#include "wallpaper/client/WallpaperHostLink.hpp"
#include "wallpaper/common/types/BackdropPlayer.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaper
{
/**
 * @brief 创建背景播放器。
 * @param descriptor 壁纸描述。
 * @param link 辅助进程链路；只有视频 / 场景用到，可为 nullptr。
 * @return 播放器；视频 / 场景而链路为 nullptr 时返回空指针。
 */
BackdropPlayerPtr createBackdropPlayer(const WallpaperDescriptor& descriptor,
                                       WallpaperHostLink* link);
}  // namespace my_dock::wallpaper
