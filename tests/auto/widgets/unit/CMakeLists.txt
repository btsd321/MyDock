# widgets 的纯逻辑用例：编解码、契约、存储、频谱分析、IP 定位与天气客户端。
# 这几个用例原本各自列了 src/widgets 源文件（宿主侧实现带 MYDOCK_TESTING 门控，
# 模块库不带该宏），因此逐条保留原清单；ip-locator / weather-client 还需要 tests/support 的假 HTTP 服务。

mydock_add_test(
    NAME       widgetcodec
    SOURCES    tst_widgetcodec.cpp
    LIBS       my_dock_ipc
    LABELS     unit
    TESTLIB    OFF
)

mydock_add_test(
    NAME    widgetcontract
    SOURCES tst_widgetcontract.cpp
    LIBS    my_dock_ipc Qt6::Gui
    LABELS  unit
    TESTLIB OFF
)

mydock_add_test(
    NAME          spectrumanalyzer
    SOURCES       tst_spectrumanalyzer.cpp
    MODULE_SRC    ${CMAKE_SOURCE_DIR}/src/widgets/host/SpectrumAnalyzer.cpp
    LIBS          Qt6::Core
    LABELS        unit
    TESTLIB       OFF
)

mydock_add_test(
    NAME       widgetstore
    SOURCES    tst_widgetstore.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetStore.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/detail/WidgetStoreSupport.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetDataStorage.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetContextImpl.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetFactory.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetWindow.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
    LIBS       Qt6::Widgets
               Qt6::Gui
    LABELS     unit
    TESTLIB    OFF
)

mydock_add_test(
    NAME       iplocator
    SOURCES    tst_iplocator.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/host/IpLocator.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/LocationCache.cpp
    LIBS       Qt6::Network
    INCLUDES   ${CMAKE_SOURCE_DIR}/tests/support
    LABELS     unit
    TESTLIB    OFF
)

mydock_add_test(
    NAME       weatherclient
    SOURCES    tst_weatherclient.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/host/WeatherClient.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WeatherClientNet.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WeatherConditions.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WeatherPayload.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/LocationCache.cpp
    LIBS       Qt6::Network
    INCLUDES   ${CMAKE_SOURCE_DIR}/tests/support
    LABELS     unit
    TESTLIB    OFF
)

# 小部件宿主监督者（dock 侧 WidgetHostSupervisor）与宿主入口（widgethost/main.cpp）的测试与编译门禁。
#
# 三个目标：
# - FakeWidgetHost  假宿主进程：WidgetHostSupervisor 的用例需要一个真实进程当宿主，
#                           崩溃、心跳与握手都依赖进程边界（定义 MYDOCK_FAKE_HOST_MAIN 出 main）
# - tst_hostsupervisor  进程级用例（QTEST_GUILESS_MAIN，无 GUI，进普通 ctest）
# - WidgetHostSmoke 宿主入口 main.cpp 的**链接**门禁：只编译不跑，保证入口能落链接
#                           （真正的可执行目标由 F 在根 CMakeLists.txt 建，这里刻意不叫 my_dock_widgets）
#
# 分层标签：本用例无 GUI，属 unit 层（标签在文件末尾统一设置）。
# 约定见 tests/README.md：路径一律 ${CMAKE_SOURCE_DIR} 绝对拼接；不要用
# set_tests_properties 强塞 QT_QPA_PLATFORM（本模块本来就无 GUI 依赖）。
# 宿主入口与监督者共用的源文件（WidgetStore / 工厂 / 窗口 / 皮肤）都是它们直接编译的 .cpp，
# 这里不重复编译 my_dock_testlib 里已有的 core/ 源文件。

# ---- 假宿主：独立可执行文件 ----
qt_add_executable(FakeWidgetHost
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/FakeWidgetHost.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetHostConnection.cpp
)

target_include_directories(FakeWidgetHost PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(FakeWidgetHost PRIVATE
    my_dock_ipc
    Qt6::Core
    # QLocalSocket 在 Qt Network 模块里（契约 §2 用的是 qtbase 已有的 network 特性）
    Qt6::Network
)

# 只有这个目标带 main：用例目标复用同一个 .cpp 里的类，不能出现两个 main
target_compile_definitions(FakeWidgetHost PRIVATE MYDOCK_FAKE_HOST_MAIN)

# ---- 监督者的进程级用例 ----
qt_add_executable(tst_hostsupervisor
    ${CMAKE_CURRENT_SOURCE_DIR}/tst_hostsupervisor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/FakeWidgetHost.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetHostSupervisor.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetHostConnection.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetStore.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/detail/WidgetStoreSupport.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetDataStorage.cpp
)

target_include_directories(tst_hostsupervisor PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_BINARY_DIR}/generated
    # WidgetHostSupervisorTestApi.hpp 等测试专用入口在 tests/support
    ${CMAKE_SOURCE_DIR}/tests/support
)

# WidgetStore.cpp 用 QGuiApplication / QScreen 采集屏幕信息（本用例不调用，只为链接）；
# QLocalServer / QLocalSocket 来自 Qt Network 模块
target_link_libraries(tst_hostsupervisor PRIVATE
    my_dock_ipc
    Qt6::Test
    Qt6::Gui
    Qt6::Network
)

# 用例里注入的生产不可见构造函数（WidgetHostSupervisor::Options）只在定义 MYDOCK_TESTING 时可见；
# 假宿主的可执行文件路径经编译宏传进来，用例不猜构建目录
target_compile_definitions(tst_hostsupervisor PRIVATE
    MYDOCK_TESTING
    "MYDOCK_FAKE_HOST_PATH=\"$<TARGET_FILE:FakeWidgetHost>\""
)

add_dependencies(tst_hostsupervisor FakeWidgetHost)

add_test(NAME tst_hostsupervisor COMMAND tst_hostsupervisor)

# ---- 宿主入口的编译门禁 ----
# 只保证 src/widgethost/main.cpp 能编译并链接到它真正用到的源文件；不 add_test、不运行。
# 显式标 EXCLUDE_FROM_ALL 会连 build 都不做，因此这里保持默认（随 all 构建）。
qt_add_executable(WidgetHostSmoke
    ${CMAKE_SOURCE_DIR}/src/widgethost/main.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetHostConnection.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/HostSession.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetContextImpl.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetFactory.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetStore.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/detail/WidgetStoreSupport.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetDataStorage.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetWindow.cpp
    ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
    ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
)

target_include_directories(WidgetHostSmoke PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(WidgetHostSmoke PRIVATE
    my_dock_ipc
    # 入口里的平台插件选择函数在这个库里（发布包只带自编译的 windowsdcomp 插件）
    my_dock_win_common
    Qt6::Widgets
    Qt6::Gui
    Qt6::Network
)

# RUN_SERIAL：该用例会拉起假宿主进程并占用命名管道，与其它用例并行时会互相干扰
# （实测 -j 8 下偶发失败，单独跑必过）。
set_tests_properties(tst_hostsupervisor PROPERTIES LABELS unit RUN_SERIAL TRUE)
