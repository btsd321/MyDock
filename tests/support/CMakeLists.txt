# tests/support —— 测试专用支撑层。
#
# 小部件/GUI 的用例都需要同一批「宿主脚手架 + 夹具」，以前每个用例的 CMakeLists 各自
# 列一遍这些源文件（7~15 行），既重复编译又容易漏。这里收成一个测试专用静态库：
#
# - 只在测试里使用，因此可以带 MYDOCK_TESTING（生产目标没有这个宏）；
# - 依赖宿主侧的窗口基类、上下文实现、工厂、存储与皮肤加载；
# - fakes/ 下的假 HTTP 服务是纯头文件，随库一起提供 include 目录。

add_library(my_dock_testlib_ui STATIC
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetContextImpl.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetFactory.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetStore.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/detail/WidgetStoreSupport.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetDataStorage.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetWindow.cpp
    ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
    ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
)

target_include_directories(my_dock_testlib_ui PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/tests/support
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_testlib_ui PUBLIC
    my_dock_core
    my_dock_render
    my_dock_win
    my_dock_widgets_proto
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    # SystemStats.cpp 的 GetIfTable2 / FreeMibTable 在这个库里
    Iphlpapi
)

# 测试专用接口（WidgetWindow / WidgetContextImpl 的 *ForTesting）由该宏门控
target_compile_definitions(my_dock_testlib_ui PUBLIC MYDOCK_TESTING)
