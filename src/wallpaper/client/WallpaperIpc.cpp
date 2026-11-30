/**
 * @file   WallpaperIpc.cpp
 * @brief  壁纸宿主管道名的计算（两端共用）。
 */
#include "ipc/SessionPipeName.hpp"
#include "wallpaper/client/WallpaperIpc.hpp"

namespace my_dock::wallpaper
{
QString wallpaperHostPipeName()
{
    return ipc::sessionScopedPipeName(wallpaperHostPipePrefix());
}
}  // namespace my_dock::wallpaper
