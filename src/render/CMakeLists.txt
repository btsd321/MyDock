# my_dock_render：皮肤层（数据契约、JSON 校验与加载、当前皮肤、三段式绘制）。
#
# 只依赖 core 与 Qt6::Gui：不得 include QWidget / Win32。绘制的位图缓存也在这一层，
# 因此它不知道「dock 长什么样」，只知道怎么把皮肤画成位图。

add_library(my_dock_render STATIC
    Skin.hpp
    SkinJson.cpp
    SkinJson.hpp
    SkinLoader.cpp
    SkinLoader.hpp
    SkinManager.cpp
    SkinManager.hpp
    SkinPainter.cpp
    SkinPainter.hpp
)

target_include_directories(my_dock_render PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_render PUBLIC
    my_dock_core
    Qt6::Gui
)
