# my_dock 模块库公共函数。
#
#   mydock_add_module(
#       NAME     my_dock_wallpaper_format          # 目标名
#       SOURCES  ByteReader.hpp PkgArchive.cpp ...  # 相对当前目录；头文件也列上便于 IDE 浏览
#       DEPS     my_dock_core Qt6::Core             # 公共依赖（依赖方向由这里表达）
#       PRIVATE_DEPS lz4::lz4                       # 只在实现里用到的依赖（可选）
#   )
#
# 约定：
# - SOURCES 里**有 .cpp** 时建 STATIC 库，依赖按 PUBLIC / PRIVATE 链接；
# - 只有头文件时建 INTERFACE 库（模块只含声明、尚无实现文件），
#   DEPS 按 INTERFACE 链接，PRIVATE_DEPS 忽略；
# - 两种形态对使用方透明：使用方一律 `target_link_libraries(x PRIVATE <NAME>)`，
#   模块加入 .cpp 后不需要改任何调用点；
# - include 根固定为 `src/` 与 `generated/`，头文件按 `"wallpaper/format/PkgArchive.hpp"` 引用。

include_guard(GLOBAL)

# 按一组源文件建模块库，并统一 include 根与依赖方向。
#
#   NAME          目标名（其它目标直接 link 这个名字）
#   SOURCES       相对当前目录的源文件；头文件也列上，便于 IDE 浏览
#   DEPS          公共依赖，按 PUBLIC / INTERFACE 传递
#   PRIVATE_DEPS  只在实现里用到的依赖；只有头文件的 INTERFACE 形态下忽略
#
# 目标形态由 SOURCES 决定：含 .cpp 时为 STATIC 库（DEPS 走 PUBLIC、PRIVATE_DEPS 走 PRIVATE），
# 否则为 INTERFACE 库（DEPS 走 INTERFACE，头文件登记为 FILE_SET HEADERS）。
# 两种形态都给使用方加上 src/ 与 generated/ 两个 include 根。
function(mydock_add_module)
    cmake_parse_arguments(ARG "" "NAME" "SOURCES;DEPS;PRIVATE_DEPS" ${ARGN})
    if(NOT ARG_NAME)
        message(FATAL_ERROR "mydock_add_module: 缺少 NAME")
    endif()

    set(_has_cpp OFF)
    foreach(_source IN LISTS ARG_SOURCES)
        if(_source MATCHES "\\.cpp$")
            set(_has_cpp ON)
        endif()
    endforeach()

    if(_has_cpp)
        add_library(${ARG_NAME} STATIC ${ARG_SOURCES})
        target_include_directories(${ARG_NAME} PUBLIC
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_BINARY_DIR}/generated
        )
        if(ARG_DEPS)
            target_link_libraries(${ARG_NAME} PUBLIC ${ARG_DEPS})
        endif()
        if(ARG_PRIVATE_DEPS)
            target_link_libraries(${ARG_NAME} PRIVATE ${ARG_PRIVATE_DEPS})
        endif()
    else()
        add_library(${ARG_NAME} INTERFACE)
        # 头文件挂在目标上：IDE 能看到，`ctest` 无关
        target_sources(${ARG_NAME} INTERFACE FILE_SET HEADERS
            BASE_DIRS ${CMAKE_SOURCE_DIR}/src
            FILES ${ARG_SOURCES})
        target_include_directories(${ARG_NAME} INTERFACE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_BINARY_DIR}/generated
        )
        if(ARG_DEPS)
            target_link_libraries(${ARG_NAME} INTERFACE ${ARG_DEPS})
        endif()
    endif()
endfunction()
