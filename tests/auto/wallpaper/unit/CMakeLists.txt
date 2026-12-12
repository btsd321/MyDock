# wallpaper 的纯逻辑用例：不依赖 GUI 平台，QImage 只做像素缓冲。
# 逐条注册而不用 mydock_add_tests_in_dir：同目录下各子模块的用例链接的库不同，目录级注册会把
# 用例重复注册并链错库。

# config.json / project.json 解析、来源优先级判定、控制协议编解码：只依赖 QtCore 层。
foreach(_wallpaper_test IN ITEMS backdropresolver wallpaperengineconfig wallpaperproject wallpaperprotocol)
    mydock_add_test(
        NAME    ${_wallpaper_test}
        SOURCES tst_${_wallpaper_test}.cpp
        LIBS    my_dock_wallpaper_common
        LABELS  unit
    )
endforeach()

# VideoDecoder / AudioDecoder：链接模块库 my_dock_wallpaper_media（FFmpeg 为其私有依赖，
# DLL 由 vcpkg applocal 部署）。视频测试样本在 data/ 下，用例里用 QFINDTESTDATA 按源码目录
# 定位真实文件（FFmpeg 只读文件路径，不读 qrc）；音频用例在临时目录合成 WAV，不入库样本。
foreach(_media_test IN ITEMS videodecoder audiodecoder videopacing)
    mydock_add_test(
        NAME    ${_media_test}
        SOURCES tst_${_media_test}.cpp
        LIBS    my_dock_wallpaper_media
        TESTLIB OFF
        LABELS  unit
    )
endforeach()

# 格式解析用例的字节由 FormatTestBytes.hpp 合成，其中 LZ4 链用 lz4 库压缩；
# lz4 的导入目标只在 src/wallpaper 目录作用域可见，这里需要再查找一次。
find_package(lz4 CONFIG REQUIRED)

# puppet 骨骼动画求值：纯 CPU（链接 scene 库取 Animator 与 format 类型），不需要图形设备。
mydock_add_test(
    NAME    particlesystem
    SOURCES tst_particlesystem.cpp
    LIBS    my_dock_wallpaper_scene
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    puppetanimator
    SOURCES tst_puppetanimator.cpp
    LIBS    my_dock_wallpaper_scene
    LABELS  unit
    TESTLIB OFF
)

foreach(_format_test IN ITEMS lz4block mdlfile pkgarchive texfile particledocument)
    mydock_add_test(
        NAME    ${_format_test}
        SOURCES tst_${_format_test}.cpp FormatTestBytes.hpp
        LIBS    my_dock_wallpaper_format lz4::lz4
        LABELS  unit
        TESTLIB OFF
    )
endforeach()

# 壁纸音轨通道：AudioChannel 属于辅助进程（不是库目标），用 MODULE_SRC 把它编进用例。
# 链接 my_dock_wallpaper_media（FFmpeg 解码）与 my_dock_win_audio（WASAPI 输出）。
mydock_add_test(
    NAME    audiochannel
    SOURCES tst_audiochannel.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/wallpaperhost/AudioChannel.cpp
    LIBS    my_dock_wallpaper_media my_dock_win_audio
    TESTLIB OFF
    LABELS  unit
)

# 帧率选择：chooseBackdropFps / refreshPeriodsFor 属于壁纸通用层，纯算术。
mydock_add_test(
    NAME    backdropframerate
    SOURCES tst_backdropframerate.cpp
    LIBS    my_dock_wallpaper_common
    TESTLIB OFF
    LABELS  unit
)

# 铺满窗口的裁切几何：coverSourceRect 属于壁纸通用层，纯算术。
mydock_add_test(
    NAME    backdropgeometry
    SOURCES tst_backdropgeometry.cpp
    LIBS    my_dock_wallpaper_common
    TESTLIB OFF
    LABELS  unit
)

# 发帧节拍：PublishPacer 属于辅助进程（不是库目标），纯算术，用 MODULE_SRC 编进用例。
mydock_add_test(
    NAME    publishpacer
    SOURCES tst_publishpacer.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/wallpaperhost/PublishPacer.cpp
    # PublishPacer 用 wallpaper::refreshPeriodsFor() 判「整数个刷新周期」，与 dock 侧同一份逻辑
    LIBS    my_dock_wallpaper_common
    TESTLIB OFF
    LABELS  unit
)

# 真实样本验证（wesample）：未设置 MYDOCK_WE_SAMPLE_PKG 时整体 QSKIP，样本不入库。
foreach(_format_test IN ITEMS scenedocument materialdocument wesample)
    mydock_add_test(
        NAME    ${_format_test}
        SOURCES tst_${_format_test}.cpp
        LIBS    my_dock_wallpaper_format
        LABELS  unit
        TESTLIB OFF
    )
endforeach()

# 场景渲染：rhi 设备（按后端参数化，无设备时 QSKIP）、场景图组装（纯 CPU）、场景渲染器。
# 渲染器用例的场景 pkg 与 TEX 由 FormatTestBytes.hpp 合成，需要 lz4。
mydock_add_test(
    NAME    renderdevice
    SOURCES tst_renderdevice.cpp
    LIBS    my_dock_wallpaper_render_vulkan my_dock_wallpaper_common
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    scenegraph
    SOURCES tst_scenegraph.cpp
    LIBS    my_dock_wallpaper_scene
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    scenerenderer
    SOURCES tst_scenerenderer.cpp FormatTestBytes.hpp
    LIBS    my_dock_wallpaper_scene lz4::lz4 d3d11 dxgi
    LABELS  unit
    TESTLIB OFF
)

# effect 链的纯 CPU 部分：条件编译求值、WE 着色器方言改写、effect 规划。三者都不需要渲染设备。
mydock_add_test(
    NAME    shaderpreprocessor
    SOURCES tst_shaderpreprocessor.cpp
    LIBS    my_dock_wallpaper_common
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    we_shadertranslator
    SOURCES tst_we_shadertranslator.cpp
    LIBS    my_dock_wallpaper_common
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    effectchain
    SOURCES tst_effectchain.cpp
    LIBS    my_dock_wallpaper_scene
    LABELS  unit
    TESTLIB OFF
)

# 背景播放器：工厂分派、静态图片播放器、远程播放器（进程内假链路，不拉起辅助进程）。
# QTEST_GUILESS_MAIN：只用 QImage 做像素缓冲，PNG 解码在 QtGui 内置，不需要平台插件。
mydock_add_test(
    NAME    backdropplayer
    SOURCES tst_backdropplayer.cpp
    LIBS    my_dock_wallpaper_client
    LABELS  unit
    TESTLIB OFF
)

# 阶段 0 实验：D3D11 共享纹理导入 Vulkan（Vulkan 场景直出方案的前提）。
# 没有 Vulkan loader、D3D11 设备或驱动不支持导入时 QSKIP，不影响常规测试。
find_package(VulkanHeaders CONFIG REQUIRED)
find_package(volk CONFIG REQUIRED)
mydock_add_test(
    NAME    gpuinterop
    SOURCES tst_gpuinterop.cpp
    LIBS    volk::volk Vulkan::Headers d3d11 dxgi
    LABELS  unit
    TESTLIB OFF
)