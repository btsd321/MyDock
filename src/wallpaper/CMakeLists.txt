# my_dock_wallpaper_*：启动台背景（静态图片 / 视频 / Wallpaper Engine 场景）。
#
# 目录与目标（下层不知道上层）：
#   format                     纯解析：PKG / TEX / LZ4 / scene.json / 材质（QtCore + lz4）
#   source                     壁纸发现：WE config.json / project.json（QtCore）
#   common                     通用基础：值类型、IPC 负载协议、几何与帧率、来源判定、渲染抽象、着色器工具
#   common/render/vulkan       Vulkan / OpenGL 渲染后端（volk / VMA / glslang 只进这个目标）
#   common/io                  场景资源读取（scene.pkg → 项目目录 → WE assets）
#   common/media               FFmpeg 封装与缩放（只有宿主链接，dock 不链 FFmpeg）
#   media                      视频 / 音频解码与节拍
#   scene                      场景模型、场景图、渲染器与 effect 链
#   client                     dock 侧：IPC 实现、宿主监督、播放器
#
# 链接边界：dock（my_dock.exe）只链接 client（client 再链 common）；FFmpeg / Vulkan / glslang
# 只进壁纸辅助进程 my_dock_wallpaper.exe，驱动或创意工坊内容崩溃不会带走 dock。
#
# 只有头文件的模块是 INTERFACE 目标，含 .cpp 的模块由 mydock_add_module 建 STATIC 库；
# 第三方库（lz4 / FFmpeg / volk / VMA / glslang）只写在用到它的模块的 PRIVATE_DEPS 里。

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
            format/MdlFile.cpp
            format/MdlFile.hpp
            format/ParticleDocument.cpp
            format/ParticleDocument.hpp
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

# 通用基础层：值类型 / 协议 / 几何 / 来源判定 / 渲染抽象 / 着色器工具。
# 这一层不碰 Vulkan、FFmpeg 与 Win32 句柄，dock 可以直接链接它。
mydock_add_module(
    NAME    my_dock_wallpaper_common
    SOURCES common/types/RenderBackend.hpp
            common/types/WallpaperTypes.hpp
            common/types/BackdropPlayer.hpp
            common/protocol/WallpaperProtocol.cpp
            common/protocol/WallpaperProtocol.hpp
            common/geometry/BackdropGeometry.cpp
            common/geometry/BackdropGeometry.hpp
            common/geometry/BackdropFrameRate.cpp
            common/geometry/BackdropFrameRate.hpp
            common/source/BackdropResolver.cpp
            common/source/BackdropResolver.hpp
            common/render/rhi/RenderDevice.hpp
            common/render/rhi/RenderTypes.hpp
            common/render/rhi/RenderValidation.cpp
            common/render/rhi/RenderValidation.hpp
            common/shader/ShaderSource.cpp
            common/shader/ShaderSource.hpp
            common/shader/ShaderPreprocessor.cpp
            common/shader/ShaderPreprocessor.hpp
            common/shader/ShaderExpressionEval.cpp
            common/shader/ShaderExpressionEval.hpp
            common/shader/ShaderExpressionParser.hpp
            common/shader/WeShaderLexer.cpp
            common/shader/WeShaderLexer.hpp
            common/shader/WeShaderLayout.cpp
            common/shader/WeShaderLayout.hpp
            common/shader/WeShaderTranslator.cpp
            common/shader/WeShaderTranslator.hpp
    DEPS    Qt6::Core Qt6::Gui my_dock_wallpaper_source
)

# 渲染后端：volk 运行时加载 vulkan-1.dll（不链接 vulkan-1.lib，没有驱动时创建设备返回空）；
# VMA 头依赖 Vulkan-Headers；glslang 把规范化 GLSL 450 编成 SPIR-V。四者都只在 PRIVATE_DEPS 里，
# 头文件只出现在 common/render/vulkan/ 的 .cpp 与内部头里。
find_package(VulkanHeaders CONFIG REQUIRED)
find_package(volk CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(glslang CONFIG REQUIRED)

mydock_add_module(
    NAME    my_dock_wallpaper_render_vulkan
    SOURCES common/render/rhi/RenderDeviceFactory.cpp
            common/render/rhi/RenderDeviceFactory.hpp
            common/render/opengl/GlRenderDevice.cpp
            common/render/opengl/GlRenderDevice.hpp
            common/render/vulkan/VkCommon.cpp
            common/render/vulkan/VkCommon.hpp
            common/render/vulkan/VkContext.cpp
            common/render/vulkan/VkContext.hpp
            common/render/vulkan/VkHandles.hpp
            common/render/vulkan/VkPipelineBuilder.cpp
            common/render/vulkan/VkPipelineBuilder.hpp
            common/render/vulkan/VkRenderDevice.cpp
            common/render/vulkan/VkRenderDevicePass.cpp
            common/render/vulkan/VkRenderDeviceResources.cpp
            common/render/vulkan/detail/VkDeviceSupport.hpp
            common/render/vulkan/VkRenderDevice.hpp
            common/render/vulkan/VkResources.cpp
            common/render/vulkan/VkResources.hpp
            common/render/vulkan/VkShaderCompiler.cpp
            common/render/vulkan/VkShaderCompiler.hpp
            common/render/vulkan/VmaUsage.cpp
            common/render/vulkan/VulkanRenderDevice.hpp
    DEPS    my_dock_wallpaper_common Qt6::Core Qt6::Gui
    PRIVATE_DEPS volk::volk Vulkan::Headers GPUOpen::VulkanMemoryAllocator
                 glslang::glslang glslang::glslang-default-resource-limits glslang::SPIRV
)

# 场景资源读取：scene.pkg → 项目目录 → WE assets。
mydock_add_module(
    NAME    my_dock_wallpaper_assets
    SOURCES common/io/SceneAssetSource.cpp
            common/io/SceneAssetSource.hpp
    DEPS    my_dock_wallpaper_common my_dock_wallpaper_format Qt6::Core
)

# FFmpeg（vcpkg 端口，LGPL 动态链接）：vcpkg 的 FindFFMPEG 只给出变量，这里封装成一个
# INTERFACE 目标，调用方只写 my_dock_ffmpeg，不再各自拼 include / 库目录 / 库列表。
# 只在 PRIVATE_DEPS 里使用，libav* 头文件不会通过 include 路径传给使用方。
find_package(FFMPEG REQUIRED)
add_library(my_dock_ffmpeg INTERFACE)
target_include_directories(my_dock_ffmpeg SYSTEM INTERFACE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(my_dock_ffmpeg INTERFACE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(my_dock_ffmpeg INTERFACE ${FFMPEG_LIBRARIES})

# 媒体基础：FFmpeg 句柄封装、软件帧缩放与 D3D11 缩放。只有宿主进程链接。
mydock_add_module(
    NAME    my_dock_wallpaper_media_base
    SOURCES common/media/FfmpegHandles.hpp
            common/media/FfmpegUtils.hpp
            common/media/FrameScaler.cpp
            common/media/FrameScaler.hpp
            common/media/D3d11FrameScaler.cpp
            common/media/D3d11FrameScaler.hpp
    DEPS    Qt6::Core Qt6::Gui
    PRIVATE_DEPS my_dock_ffmpeg
)

# dock 侧：协议实现、宿主监督与播放器。只依赖通用层，不链 FFmpeg / Vulkan。
mydock_add_module(
    NAME    my_dock_wallpaper_client
    SOURCES client/WallpaperIpc.cpp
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
    DEPS    my_dock_core my_dock_ipc my_dock_wallpaper_common
            Qt6::Core Qt6::Gui Qt6::Concurrent
)

# 场景：模型 → 场景图 → effect 链 → 渲染器。渲染器同时用到资产读取与 Vulkan 后端。
mydock_add_module(
    NAME    my_dock_wallpaper_scene
    SOURCES scene/EffectChain.cpp
            scene/EffectChain.hpp
            scene/ParticleSystem.cpp
            scene/ParticleSystem.hpp
            scene/PuppetAnimator.cpp
            scene/PuppetAnimator.hpp
            scene/SceneGraph.cpp
            scene/SceneGraph.hpp
            scene/SceneRenderer.cpp
            scene/SceneRendererOpen.cpp
            scene/SceneRendererUpload.cpp
            scene/SceneTextureUploader.cpp
            scene/SceneTextureUploader.hpp
            scene/SceneRendererPipelines.cpp
            scene/SceneRendererEffects.cpp
            scene/SceneRendererImpl.hpp
            scene/detail/SceneRendererTypes.hpp
            scene/SceneRenderer.hpp
    DEPS    my_dock_wallpaper_common my_dock_wallpaper_assets my_dock_wallpaper_render_vulkan
            my_dock_wallpaper_source my_dock_wallpaper_format Qt6::Core Qt6::Gui
)

# 媒体：视频 / 音频解码与播放节拍（FFmpeg 为私有依赖，DLL 由 vcpkg applocal 部署）。
mydock_add_module(
    NAME    my_dock_wallpaper_media
    SOURCES media/AudioDecoder.cpp
            media/AudioDecoder.hpp
            media/VideoDecoder.cpp
            media/VideoDecoder.hpp
            media/VideoDecoderImpl.cpp
            media/VideoDecoderImpl.hpp
            media/VideoDecoderSupport.hpp
            media/VideoDecoderPull.cpp
            media/VideoPacing.cpp
            media/VideoPacing.hpp
    DEPS    my_dock_wallpaper_media_base Qt6::Core Qt6::Gui my_dock_ipc
    PRIVATE_DEPS my_dock_ffmpeg
)
