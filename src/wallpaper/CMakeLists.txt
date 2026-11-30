# my_dock_wallpaper_*：启动台背景（静态图片 / 视频 / Wallpaper Engine 场景）。
#
# 分层（下层不知道上层）：
#   my_dock_wallpaper_format  纯解析：PKG / TEX / LZ4 / scene.json / 材质（QtCore + lz4）
#   my_dock_wallpaper_source  壁纸发现：WE config.json / project.json（QtCore）
#   my_dock_wallpaper_media   FFmpeg 视频解码（libav* 只出现在 .cpp）
#   my_dock_wallpaper_scene   场景模型 + rhi 渲染抽象（后端：Vulkan；OpenGL 后端创建时返回「未实现」）
#   my_dock_wallpaper_client  dock 侧：描述符、协议、来源判定、播放器接口
#
# 链接边界：dock（my_dock.exe）只链接 client；FFmpeg / Vulkan / glslang 只进
# 壁纸辅助进程 my_dock_wallpaper.exe，驱动或创意工坊内容崩溃不会带走 dock。
#
# 只有头文件的模块是 INTERFACE 目标，含 .cpp 的模块由 mydock_add_module 建 STATIC 库；
# 第三方库（lz4 / FFmpeg / volk / VMA / glslang）只写在用到它的模块的 PRIVATE_DEPS 里。

mydock_add_module(
    NAME    my_dock_wallpaper_client
    SOURCES BackdropPlayer.hpp
            BackdropResolver.hpp
            RenderBackend.hpp
            WallpaperProtocol.hpp
            WallpaperTypes.hpp
    DEPS    my_dock_core Qt6::Core Qt6::Gui
)

# lz4（vcpkg 端口）只给格式解析层用：PKG 条目链与 TEXB mip 的 LZ4 块
find_package(lz4 CONFIG REQUIRED)

mydock_add_module(
    NAME    my_dock_wallpaper_format
    SOURCES format/ByteReader.hpp
            format/FormatError.hpp
            format/FormatLimits.hpp
            format/JsonValues.cpp
            format/JsonValues.hpp
            format/Lz4Block.cpp
            format/Lz4Block.hpp
            format/MaterialDocument.cpp
            format/MaterialDocument.hpp
            format/PkgArchive.cpp
            format/PkgArchive.hpp
            format/SceneDocument.cpp
            format/SceneDocument.hpp
            format/TexFile.cpp
            format/TexFile.hpp
    DEPS    Qt6::Core Qt6::Gui
    PRIVATE_DEPS lz4::lz4
)

mydock_add_module(
    NAME    my_dock_wallpaper_source
    SOURCES source/WallpaperEngineConfig.hpp
            source/WallpaperProject.hpp
    DEPS    Qt6::Core
)

mydock_add_module(
    NAME    my_dock_wallpaper_media
    SOURCES media/VideoDecoder.hpp
    DEPS    Qt6::Core Qt6::Gui
)

mydock_add_module(
    NAME    my_dock_wallpaper_scene
    SOURCES scene/rhi/RenderDevice.hpp
            scene/rhi/RenderDeviceFactory.hpp
            scene/rhi/RenderTypes.hpp
    DEPS    my_dock_wallpaper_client my_dock_wallpaper_format Qt6::Core Qt6::Gui
)
