# wallpaper 的纯逻辑用例：不依赖 GUI 平台，QImage 只做像素缓冲。

# config.json / project.json 解析、来源优先级判定、控制协议编解码：只依赖 QtCore 层。
foreach(_wallpaper_test IN ITEMS backdropresolver wallpaperengineconfig wallpaperproject wallpaperprotocol)
    mydock_add_test(
        NAME    ${_wallpaper_test}
        SOURCES tst_${_wallpaper_test}.cpp
        LIBS    my_dock_wallpaper_client my_dock_wallpaper_source
        LABELS  unit
    )
endforeach()

# VideoDecoder：链接模块库 my_dock_wallpaper_media（FFmpeg 为其私有依赖，DLL 由 vcpkg applocal 部署）。
# 测试样本在 data/ 下，用例里用 QFINDTESTDATA 按源码目录定位真实文件（FFmpeg 只读文件路径，不读 qrc）。
# 逐条注册而不用 mydock_add_tests_in_dir：目录收集会把本用例再注册一遍且链错库。
mydock_add_test(
    NAME    videodecoder
    SOURCES tst_videodecoder.cpp
    LIBS    my_dock_wallpaper_media
    TESTLIB OFF
    LABELS  unit
)
