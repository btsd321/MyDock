# 壁纸模块纯逻辑用例。逐条注册：同目录下其他子模块的用例依赖不同，避免目录级注册互相牵连。
#
# 格式解析用例的字节由 FormatTestBytes.hpp 合成，其中 LZ4 链用 lz4 库压缩；
# lz4 的导入目标只在 src/wallpaper 目录作用域可见，这里需要再查找一次。
find_package(lz4 CONFIG REQUIRED)

mydock_add_test(
    NAME    lz4block
    SOURCES tst_lz4block.cpp FormatTestBytes.hpp
    LIBS    my_dock_wallpaper_format lz4::lz4
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    pkgarchive
    SOURCES tst_pkgarchive.cpp FormatTestBytes.hpp
    LIBS    my_dock_wallpaper_format lz4::lz4
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    texfile
    SOURCES tst_texfile.cpp FormatTestBytes.hpp
    LIBS    my_dock_wallpaper_format lz4::lz4
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    scenedocument
    SOURCES tst_scenedocument.cpp
    LIBS    my_dock_wallpaper_format
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME    materialdocument
    SOURCES tst_materialdocument.cpp
    LIBS    my_dock_wallpaper_format
    LABELS  unit
    TESTLIB OFF
)

# 真实样本手工验证：未设置 MYDOCK_WE_SAMPLE_PKG 时整体 QSKIP，样本不入库。
mydock_add_test(
    NAME    wesample
    SOURCES tst_wesample.cpp
    LIBS    my_dock_wallpaper_format
    LABELS  unit
    TESTLIB OFF
)
