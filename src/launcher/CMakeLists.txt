# my_dock_launcher：启动台数据层（扫描 / 过滤 / 分页 / 用户条目与落盘）。
#
# 只依赖 Qt6::Core 与 core：不碰 QWidget，也不碰 Win32。

add_library(my_dock_launcher STATIC
    LaunchPadItem.hpp
    LaunchPadItemJson.cpp
    LaunchPadItemJson.hpp
    LaunchPadDrop.cpp
    LaunchPadDrop.hpp
    LaunchPadGrid.cpp
    LaunchPadGrid.hpp
    LaunchPadItems.cpp
    LaunchPadItems.hpp
    LaunchPadItemsStore.cpp
    LaunchPadItemsStore.hpp
    LaunchPadLayout.cpp
    LaunchPadLayout.hpp
    LaunchPadLogging.hpp
    LaunchPadIndexScanner.cpp
    LaunchPadIndexScanner.hpp
    LaunchPadModel.cpp
    LaunchPadQueryMatcher.cpp
    LaunchPadQueryMatcher.hpp
    LaunchPadModel.hpp
    LaunchPadSlide.cpp
    LaunchPadSlide.hpp
    PinyinTable.cpp
    PinyinTable.hpp
    PinyinTableData.inc
)

target_include_directories(my_dock_launcher PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_launcher PUBLIC
    my_dock_core
    Qt6::Core
)
