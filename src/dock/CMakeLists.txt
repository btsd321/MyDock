# my_dock_docklayer：dock 的纯逻辑层（布局与自动隐藏几何）。
#
# 目录名是 dock、目标名带 layer 后缀：避免与 Qt 的 target 命名习惯冲突，
# 也避免和 `my_dock_dock` 这种「项目名 + 模块名」重复拗口。

add_library(my_dock_docklayer STATIC
    AutoHide.cpp
    AutoHide.hpp
    DockLayout.cpp
    DockLayout.hpp
    MagnifyCursor.cpp
    MagnifyCursor.hpp
    MagnifyFrame.cpp
    MagnifyFrame.hpp
    MagnifyLayout.cpp
    MagnifyLayout.hpp
    Spring.cpp
    Spring.hpp
)

target_include_directories(my_dock_docklayer PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

# 纯几何只用到 core 的条目类型与 QRect/QSize
target_link_libraries(my_dock_docklayer PUBLIC my_dock_core)
