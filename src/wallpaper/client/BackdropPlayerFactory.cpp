/**
 * @file   BackdropPlayerFactory.cpp
 * @brief  背景播放器工厂的实现（分派规则见头文件）。
 */
#include <memory>
#include <type_traits>
#include <variant>

#include "wallpaper/client/BackdropPlayerFactory.hpp"
#include "wallpaper/client/RemoteBackdropPlayer.hpp"
#include "wallpaper/client/StaticImagePlayer.hpp"

namespace my_dock::wallpaper
{
BackdropPlayerPtr createBackdropPlayer(const WallpaperDescriptor& descriptor,
                                       WallpaperHostLink* link)
{
    return std::visit(
        [&](const auto& source) -> BackdropPlayerPtr
        {
            using Source = std::decay_t<decltype(source)>;
            if constexpr (std::is_same_v<Source, ImageSource>)
            {
                return std::make_unique<StaticImagePlayer>(source.path);
            }
            else if constexpr (std::is_same_v<Source, VideoSource> ||
                               std::is_same_v<Source, SceneSource>)
            {
                if (link == nullptr)
                {
                    return nullptr;
                }
                return std::make_unique<RemoteBackdropPlayer>(descriptor, link);
            }
            else
            {
                static_assert(!sizeof(Source*), "未处理的壁纸来源类型");
                return nullptr;
            }
        },
        descriptor.source);
}
}  // namespace my_dock::wallpaper
