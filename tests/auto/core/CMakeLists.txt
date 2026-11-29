# tests/auto/core —— core 模块的自动用例。
#
# 子目录是「层」，层决定 label 与运行环境（unit / widget / desktop）。
# 新增用例只需往对应层目录放 tst_<名字>.cpp，不用改任何 CMake。

file(GLOB _mydock_core_layers CONFIGURE_DEPENDS
    LIST_DIRECTORIES true ${CMAKE_CURRENT_SOURCE_DIR}/*)

foreach(_mydock_core_layer IN LISTS _mydock_core_layers)
    if(IS_DIRECTORY "${_mydock_core_layer}" AND
       EXISTS "${_mydock_core_layer}/CMakeLists.txt")
        add_subdirectory("${_mydock_core_layer}")
    endif()
endforeach()
