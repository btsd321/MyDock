# 小部件的 GUI 用例：真 QWidget + 渲染断言。层是 widget，helper 会注入无头平台
# （QT_QPA_PLATFORM=minimal，本仓库 Qt 没有 offscreen 插件）并设 MYDOCK_GUI_TESTS=1。
#
# 组织方式对齐 Qt Creator 的 add_qtc_test 与 Qt 的 qt_internal_add_test：
# - 公共脚手架（WidgetContextImpl / Factory / Store / Window / 皮肤）来自 my_dock_testlib_ui；
# - 每个用例只声明自己的差异：被测部件实现（MODULE_SRC）、额外链接库（LIBS）、
#   测试数据（DATA / DATA_AS，路径与主程序一致）。
# - 本地夹具头（*TestFakes.hpp）靠同目录 include 找到，**不要**列进 SOURCES：
#   列进去会让 AUTOMOC 单独解析被测部件头文件，反而暴露无关的包含顺序问题。

mydock_add_test(
    NAME       batterywidget
    SOURCES    tst_batterywidget.cpp
               HeaderSelfContainment.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/BatteryWidget.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
    LABELS     widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)

mydock_add_test(
    NAME       calendarwidget
    SOURCES    tst_calendarwidget.cpp
               HeaderSelfContainment.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/CalendarWidget.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
    LABELS     widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)

mydock_add_test(
    NAME       clockwidget
    SOURCES    tst_clockwidget.cpp
               HeaderSelfContainment.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/ClockWidget.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
    LABELS     widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)

mydock_add_test(
    NAME       noteswidget
    SOURCES    tst_noteswidget.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/NotesWidget.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
    LABELS     widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)

mydock_add_test(
    NAME       spectrumwidget
    SOURCES    tst_spectrumwidget.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/SpectrumWidget.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/SpectrumAnalyzer.cpp
               ${CMAKE_SOURCE_DIR}/src/win/audio/AudioLoopback.cpp
               ${CMAKE_SOURCE_DIR}/src/win/audio/AudioLoopbackWorker.cpp
               ${CMAKE_SOURCE_DIR}/src/win/audio/AudioCallbackGuard.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
               # AudioLoopbackWorker 用 AvSetMmThreadCharacteristicsW
               Avrt
    LABELS     widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)

mydock_add_test(
    NAME       sysmonwidget
    SOURCES    tst_sysmonwidget.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/SysMonWidget.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
               Iphlpapi
    # 用例断言 :/icons/app/app-launcher.png 可解码；部件自身从 :/icons/ui/*.svg 取图标，
    # 资源路径必须与主程序一致，所以用 DATA_AS 显式给别名。
    DATA_AS    ${CMAKE_SOURCE_DIR}/assets/icons/app/app-launcher.png
               icons/app/app-launcher.png
               ${CMAKE_SOURCE_DIR}/assets/icons/ui/cpu.svg
               icons/ui/cpu.svg
               ${CMAKE_SOURCE_DIR}/assets/icons/ui/device-desktop-analytics.svg
               icons/ui/device-desktop-analytics.svg
               ${CMAKE_SOURCE_DIR}/assets/icons/ui/server.svg
               icons/ui/server.svg
               ${CMAKE_SOURCE_DIR}/assets/icons/ui/network.svg
               icons/ui/network.svg
    LABELS     widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)

mydock_add_test(
    NAME       todowidget
    SOURCES    tst_todowidget.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/TodoWidget.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
    LABELS     widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)

mydock_add_test(
    NAME       weatherwidget
    SOURCES    tst_weatherwidget.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/WeatherWidget.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/items/WeatherWidgetUi.cpp
               # 用例用 FakeIpLocator 继承 IpLocator，需要基类的实现（含 moc）
               ${CMAKE_SOURCE_DIR}/src/widgets/host/IpLocator.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WeatherClient.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WeatherClientNet.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WeatherConditions.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WeatherPayload.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
               Qt6::Network
               # SystemLocation.cpp 的 WinRT 符号（RoGetActivationFactory 等）
               windowsapp
    LABELS     widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)

mydock_add_test(
    NAME    widgetwindow
    SOURCES tst_widgetwindow.cpp
    LIBS    my_dock_testlib_ui
            Qt6::Widgets
            Qt6::Gui
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
    INCLUDES  ${CMAKE_SOURCE_DIR}/tests/support
)