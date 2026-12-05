# my_dock 测试入口。
#
# 目录结构：tests/auto/<模块>/<层>/tst_<类名>.cpp（层 = unit / widget / desktop），
# 公共夹具与测试支撑库在 tests/support/。约定见 tests/README.md。
#
# 本文件只做三件事：引入测试目标公共函数、定义纯逻辑用例共用的静态库、挂载 auto/ 与 support/。
# 具体目标写在各模块/层的 CMakeLists.txt 里，新增用例不需要修改本文件。
#
# 注意：Qt Test 的 QTEST_GUILESS_MAIN / QTEST_MAIN 会在各自 .cpp 里定义 main，
# 因此每个 tst_*.cpp 必须是独立可执行文件，不能链进同一个目标。

# ---- 测试目标公共函数 ----
list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
include(MyDockTest)

# ---- 纯逻辑用例共用的静态库 ----
# 这里单独编译 core / dock / launcher 的源码而不是链模块库：部分测试专用接口
# （LaunchPadModel::setScanRootsForTesting / setEntriesForTesting / launchCount）
# 只在定义 MYDOCK_TESTING 时可见，而模块库是不带该宏编的。
# 生产目标没有该宏，生产代码误用测试接口会直接编译失败。
add_library(my_dock_testlib STATIC
    ${CMAKE_SOURCE_DIR}/src/core/DockItem.cpp
    ${CMAKE_SOURCE_DIR}/src/core/DockModel.cpp
    ${CMAKE_SOURCE_DIR}/src/core/RunningMatch.cpp
    ${CMAKE_SOURCE_DIR}/src/dock/AutoHide.cpp
    ${CMAKE_SOURCE_DIR}/src/dock/DockLayout.cpp
    ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItemJson.cpp
    ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadGrid.cpp
    ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItems.cpp
    ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItemsStore.cpp
    ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadIndexScanner.cpp
    ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadModel.cpp
    ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadQueryMatcher.cpp
    ${CMAKE_SOURCE_DIR}/src/launcher/PinyinTable.cpp
)

target_include_directories(my_dock_testlib PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_testlib PUBLIC Qt6::Core)

target_compile_definitions(my_dock_testlib PUBLIC MYDOCK_TESTING)

# ---- 挂载 ----
# support/ 提供测试支撑库 my_dock_testlib_ui（小部件/窗口用例的脚手架与夹具），
# 必须在 auto/ 之前挂载，auto/ 下的目标才能链接它。
add_subdirectory(support)
add_subdirectory(auto)
