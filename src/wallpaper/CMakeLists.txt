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
    SOURCES BackdropFrameRate.cpp
            BackdropGeometry.cpp
            BackdropGeometry.hpp
            BackdropFrameRate.hpp
            BackdropPlayer.hpp
            BackdropResolver.cpp
            BackdropResolver.hpp
            RenderBackend.hpp
            WallpaperProtocol.cpp
            WallpaperProtocol.hpp
            WallpaperTypes.hpp
            client/WallpaperIpc.cpp
            client/WallpaperIpc.hpp
            client/WallpaperHostSupervisor.cpp
            client/WallpaperHostSupervisor.hpp
            client/StaticImagePlayer.cpp
            client/StaticImagePlayer.hpp
            client/RemoteBackdropPlayer.cpp
            client/RemoteBackdropPlayer.hpp
            client/BackdropPlayerFactory.cpp
            client/BackdropPlayerFactory.hpp
            client/WallpaperHostLink.hpp
    # my_dock_ipc：方法方向表与编解码参数（WallpaperIpc.hpp）用到 ipc::FrameCodec 的参数类型
    # Qt6::Concurrent：StaticImagePlayer 在线程池里解码图片
    DEPS    my_dock_core my_dock_ipc my_dock_wallpaper_source Qt6::Core Qt6::Gui Qt6::Concurrent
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
    SOURCES source/WallpaperEngineConfig.cpp
            source/WallpaperEngineConfig.hpp
            source/WallpaperProject.cpp
            source/WallpaperProject.hpp
    DEPS    Qt6::Core
)

# FFmpeg（vcpkg 端口，LGPL 动态链接）：vcpkg 的 FindFFMPEG 只给出变量，这里封装成一个
# INTERFACE 目标，调用方只写 my_dock_ffmpeg，不再各自拼 include / 库目录 / 库列表。
# 只在 PRIVATE_DEPS 里使用，libav* 头文件不会通过 include 路径传给使用方。
find_package(FFMPEG REQUIRED)
add_library(my_dock_ffmpeg INTERFACE)
target_include_directories(my_dock_ffmpeg SYSTEM INTERFACE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(my_dock_ffmpeg INTERFACE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(my_dock_ffmpeg INTERFACE ${FFMPEG_LIBRARIES})

mydock_add_module(
    NAME    my_dock_wallpaper_media
    SOURCES media/AudioDecoder.cpp
            media/AudioDecoder.hpp
            media/D3d11FrameScaler.cpp
            media/D3d11FrameScaler.hpp
            media/FfmpegHandles.hpp
            media/FfmpegUtils.hpp
            media/FrameScaler.cpp
            media/FrameScaler.hpp
            media/VideoDecoder.cpp
            media/VideoDecoder.hpp
            media/VideoPacing.cpp
            media/VideoPacing.hpp
    DEPS    Qt6::Core Qt6::Gui my_dock_ipc
    PRIVATE_DEPS my_dock_ffmpeg
)

# Vulkan 后端：volk 运行时加载 vulkan-1.dll（不链接 vulkan-1.lib，没有驱动时创建设备返回空）；
# VMA 头依赖 Vulkan-Headers；glslang 把规范化 GLSL 450 编成 SPIR-V。四者都只在 PRIVATE_DEPS 里，
# 头文件只出现在 scene/vulkan/ 的 .cpp 与内部头里。
find_package(VulkanHeaders CONFIG REQUIRED)
find_package(volk CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(glslang CONFIG REQUIRED)

mydock_add_module(
    NAME    my_dock_wallpaper_scene
    SOURCES scene/EffectChain.cpp
            scene/EffectChain.hpp
            scene/SceneGraph.cpp
            scene/SceneGraph.hpp
            scene/SceneAssetSource.cpp
    scene/SceneAssetSource.hpp
    scene/SceneRenderer.cpp
            scene/SceneRenderer.hpp
            scene/ShaderPreprocessor.cpp
            scene/ShaderPreprocessor.hpp
            scene/ShaderSource.cpp
            scene/ShaderSource.hpp
            scene/WeShaderLayout.cpp
    scene/WeShaderLayout.hpp
    scene/WeShaderLexer.cpp
    scene/WeShaderLexer.hpp
    scene/WeShaderTranslator.cpp
            scene/WeShaderTranslator.hpp
            scene/opengl/GlRenderDevice.cpp
            scene/opengl/GlRenderDevice.hpp
            scene/rhi/RenderDevice.hpp
            scene/rhi/RenderDeviceFactory.cpp
            scene/rhi/RenderDeviceFactory.hpp
            scene/rhi/RenderTypes.hpp
            scene/rhi/RenderValidation.cpp
            scene/rhi/RenderValidation.hpp
            scene/vulkan/VkCommon.cpp
            scene/vulkan/VkCommon.hpp
            scene/vulkan/VkContext.cpp
            scene/vulkan/VkContext.hpp
            scene/vulkan/VkHandles.hpp
            scene/vulkan/VkPipelineBuilder.cpp
            scene/vulkan/VkPipelineBuilder.hpp
            scene/vulkan/VkRenderDevice.cpp
            scene/vulkan/VkRenderDevice.hpp
            scene/vulkan/VkResources.cpp
            scene/vulkan/VkResources.hpp
            scene/vulkan/VkShaderCompiler.cpp
            scene/vulkan/VkShaderCompiler.hpp
            scene/vulkan/VmaUsage.cpp
            scene/vulkan/VulkanRenderDevice.hpp
    DEPS    my_dock_wallpaper_client my_dock_wallpaper_format Qt6::Core Qt6::Gui
    PRIVATE_DEPS volk::volk Vulkan::Headers GPUOpen::VulkanMemoryAllocator
                 glslang::glslang glslang::glslang-default-resource-limits glslang::SPIRV
)
