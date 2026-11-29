# tests/auto —— 自动用例（ctest 跑的全部内容）。
#
# 布局：tests/auto/<模块>/<层>/tst_*.cpp，模块名与 src/ 顶层同名（小写、无连字符），
# 层只能是 unit / widget / desktop（决定 ctest label 与运行环境）。
# 具体约定见 tests/README.md。

file(GLOB _mydock_test_modules CONFIGURE_DEPENDS
    LIST_DIRECTORIES true ${CMAKE_CURRENT_SOURCE_DIR}/*)

foreach(_mydock_test_module IN LISTS _mydock_test_modules)
    if(IS_DIRECTORY "${_mydock_test_module}" AND
       EXISTS "${_mydock_test_module}/CMakeLists.txt")
        add_subdirectory("${_mydock_test_module}")
    endif()
endforeach()
