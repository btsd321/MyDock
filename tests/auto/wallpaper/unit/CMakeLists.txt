# wallpaper 的纯逻辑用例：不依赖 GUI 平台，QImage 只做像素缓冲。

# VideoDecoder：链接模块库 my_dock_wallpaper_media（FFmpeg 为其私有依赖，DLL 由 vcpkg applocal 部署）。
# 测试样本在 data/ 下，用例里用 QFINDTESTDATA 按源码目录定位真实文件（FFmpeg 只读文件路径，不读 qrc）。
mydock_add_test(
    NAME    videodecoder
    SOURCES tst_videodecoder.cpp
    LIBS    my_dock_wallpaper_media
    TESTLIB OFF
    LABELS  unit
)
