# render 的单元用例：皮肤契约、加载、当前皮肤与三段式绘制。
# SkinPainter 的 cachedBackgroundsForTesting 由 MYDOCK_TESTING 门控，模块库不带该宏，
# 因此本目录额外把该文件编进每个用例（对象优先于静态库，不会重复定义）。
mydock_add_tests_in_dir(
    LIBS       my_dock_render
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/render/SkinPainter.cpp
    INCLUDES   ${CMAKE_SOURCE_DIR}/tests/support
    LABELS     unit
)