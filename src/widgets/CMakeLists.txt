# my_dock_widgets_proto：dock 进程与宿主进程共用的协议层。
#
# WidgetHostConnection / WidgetHostSupervisor / WidgetStore 由 dock 与宿主共同链接，帧格式、
# 握手与进程监督来自 my_dock_ipc，只编译一次。

add_library(my_dock_widgets_proto STATIC
    host/WidgetHostConnection.cpp
    host/WidgetHostConnection.hpp
    host/WidgetProtocol.hpp
    host/WidgetStore.cpp
    host/WidgetStore.hpp
    host/detail/WidgetStoreSupport.cpp
    host/detail/WidgetStoreSupport.hpp
    # dock 侧的进程监督者：DockWidgetHost 拉宿主进程要用它，因此归协议层库
    host/WidgetHostSupervisor.cpp
    host/WidgetHostSupervisor.hpp
)

target_include_directories(my_dock_widgets_proto PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_widgets_proto PUBLIC
    my_dock_ipc
    my_dock_core
    Qt6::Core
    Qt6::Gui
    Qt6::Network
)

# my_dock_widgets_host：宿主进程侧的会话、上下文、窗口与 8 个内置小部件。
#
# 只有 my_dock_widgets.exe 链接它：dock 进程不该把宿主窗口代码拉进自己的二进制
# （`scripts/offline-check.ps1` 也依赖「联网实现只出现在天气模块」这条边界）。

add_library(my_dock_widgets_host STATIC
    host/HostSession.cpp
    host/HostSession.hpp
    host/WidgetContextImpl.cpp
    host/WidgetDataStorage.cpp
    host/WidgetDataStorage.hpp
    host/WidgetContextImpl.hpp
    host/WidgetFactory.cpp
    host/WidgetWindow.cpp
    host/WidgetWindow.hpp
    host/IpLocator.cpp
    host/IpLocator.hpp
    host/SpectrumAnalyzer.cpp
    host/SpectrumAnalyzer.hpp
    host/WeatherClient.cpp
    host/WeatherClient.hpp
    host/WeatherClientNet.cpp
    host/WeatherConditions.cpp
    host/WeatherConditions.hpp
    host/WeatherPayload.cpp
    host/WeatherPayload.hpp
    items/BatteryWidget.cpp
    items/CalendarWidget.cpp
    items/ClockWidget.cpp
    items/NotesWidget.cpp
    items/SpectrumWidget.cpp
    items/SysMonWidget.cpp
    items/TodoWidget.cpp
    items/WeatherWidget.cpp
    items/WeatherWidgetUi.cpp
)

target_include_directories(my_dock_widgets_host PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_widgets_host PUBLIC
    my_dock_widgets_proto
    my_dock_core
    my_dock_render
    # 宿主侧数据源（电池 / 系统统计 / 定位 / 音频回环）都在 my_dock_win 里，
    # 小部件的上下文与电池部件直接用到它们
    my_dock_win
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
)
