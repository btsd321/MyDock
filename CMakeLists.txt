# my_dock 构建入口。
# 约定：版本号只在 project() 里定义一次，CI 与资源版本信息都从这里取。

cmake_minimum_required(VERSION 3.24...4.0)

project(my_dock VERSION 0.4.0 LANGUAGES CXX)

# 中文版 MSVC 下修正 Ninja 头文件依赖前缀，否则改头文件不会触发重编
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/MsvcShowIncludes.cmake)

# 说明：前缀修正后 Ninja 能识别并吞掉依赖行；scripts/build.ps1 仍保留输出过滤，
# 作为探测失败（警告分支）时的兜底，避免日志刷屏。

# ---- 语言标准与警告 ----
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # /utf-8：源码为 UTF-8 无 BOM；/permissive-：严格一致性；/WX：警告即错误
    # /external:W0：第三方头文件（Qt/vcpkg）不参与警告，避免用 /WX 拦住依赖
    add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /external:W0)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/WX>)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Werror)
endif()

# 可选：内存错误检测（Debug 排查悬垂指针时打开 -DMYDOCK_ENABLE_ASAN=ON）
option(MYDOCK_ENABLE_ASAN "Enable AddressSanitizer (MSVC /fsanitize=address)" OFF)
if(MYDOCK_ENABLE_ASAN AND MSVC)
    add_compile_options(/fsanitize=address)
    add_link_options(/INFERASANLIBS)
endif()

# ---- Qt ----
# Network：dock 侧只用 QLocalServer / QLocalSocket（KDSingleApplication 的单实例锁与
# 到宿主的命名管道），dock 本身**不发互联网请求**；真正联网的只有宿主里的天气模块
# （契约见 docs/widget-host.md §1、§8）。
# 因此判据不是「链接了哪个 Qt 模块」，而是「dock 目标链接的源码里不出现
# QNetworkAccessManager」，由 scripts/offline-check.ps1 按 src/**/*.cpp|hpp 的白名单核对。
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Concurrent Network Test ShaderTools)
qt_standard_project_setup(REQUIRES 6.5)

# 单实例：KDSingleApplication（MIT，vcpkg 端口），底层为 QLocalServer/QLocalSocket + 锁
find_package(KDSingleApplication-qt6 CONFIG REQUIRED)
# 定长块池：启动台壁纸帧缓冲复用（Boost.Pool，BSL-1.0，vcpkg 端口 boost-pool，纯头文件）
find_package(boost_pool CONFIG REQUIRED)

# ---- 版本头：全仓库唯一来源 ----
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/Version.hpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/my_dock/Version.hpp
    @ONLY
)

# ---- 资源清单（dock 与宿主共用）----
# 图标与皮肤素材编译进可执行文件，运行时通过 :/icons/app/<name>.png、:/skins/<id>/skin.json
# 访问，不依赖工作目录。
# 为什么抽成变量：宿主（my_dock_widgets）自己用 SkinLoader 查 :/skins/<id>，内置小部件
# 查 :/icons/ui/*，两个目标必须编进同一份清单，否则会出现「dock 能换肤、小部件不换」。
# 新增皮肤时把它的 skin.json 与背景 PNG 一起列进来（PNG 由 scripts/make-skins.ps1 生成）。
set(MYDOCK_APP_ASSETS
    assets/icons/app/app-center.png
    assets/icons/app/app-launcher.png
    assets/icons/app/battery.png
    assets/icons/app/calculator.png
    assets/icons/app/computer.png
    assets/icons/app/start-menu.png
    assets/icons/app/terminal.png
    assets/icons/app/calendar.png
    assets/icons/app/clock.png
    assets/icons/app/cpu.png
    assets/icons/app/folder.png
    assets/icons/app/launchpad.png
    assets/icons/app/list-menu.png
    assets/icons/app/lock.png
    assets/icons/app/logout.png
    assets/icons/app/network.png
    assets/icons/app/notepad.png
    assets/icons/app/separator.png
    assets/icons/app/task-manager.png
    assets/icons/app/note.png
    assets/icons/app/power.png
    assets/icons/app/restart.png
    assets/icons/app/screenshot.png
    assets/icons/app/settings.png
    assets/icons/app/shutdown.png
    assets/icons/app/sleep.png
    assets/icons/app/spectrum.png
    assets/icons/app/todo.png
    assets/icons/app/trash.png
    assets/icons/app/weather.png
    assets/icons/app/widgets.png
    assets/icons/ui/activity.svg
    assets/icons/ui/adjustments.svg
    assets/icons/ui/apps.svg
    assets/icons/ui/battery-3.svg
    assets/icons/ui/brand-windows.svg
    assets/icons/ui/calculator.svg
    assets/icons/ui/calendar.svg
    assets/icons/ui/clock.svg
    assets/icons/ui/cloud-question.svg
    assets/icons/ui/cloud-rain.svg
    assets/icons/ui/cloud-snow.svg
    assets/icons/ui/cloud-storm.svg
    assets/icons/ui/cloud.svg
    assets/icons/ui/contrast.svg
    assets/icons/ui/cpu.svg
    assets/icons/ui/device-desktop-analytics.svg
    assets/icons/ui/device-desktop.svg
    assets/icons/ui/door-exit.svg
    assets/icons/ui/droplet.svg
    assets/icons/ui/eye-off.svg
    assets/icons/ui/file-plus.svg
    assets/icons/ui/folder-open.svg
    assets/icons/ui/folder-plus.svg
    assets/icons/ui/folder.svg
    assets/icons/ui/gauge.svg
    assets/icons/ui/haze.svg
    assets/icons/ui/keyboard.svg
    assets/icons/ui/layout-dashboard.svg
    assets/icons/ui/link.svg
    assets/icons/ui/list-check.svg
    assets/icons/ui/list-details.svg
    assets/icons/ui/lock.svg
    assets/icons/ui/logout.svg
    assets/icons/ui/minus.svg
    assets/icons/ui/moon-stars.svg
    assets/icons/ui/moon.svg
    assets/icons/ui/network.svg
    assets/icons/ui/note.svg
    assets/icons/ui/palette.svg
    assets/icons/ui/player-stop.svg
    assets/icons/ui/plus.svg
    assets/icons/ui/power.svg
    assets/icons/ui/refresh.svg
    assets/icons/ui/rocket.svg
    assets/icons/ui/screenshot.svg
    assets/icons/ui/server.svg
    assets/icons/ui/settings.svg
    assets/icons/ui/sun.svg
    assets/icons/ui/thermometer.svg
    assets/icons/ui/trash.svg
    assets/icons/ui/wave-sine.svg
    assets/icons/ui/wind.svg
    # ---- 内置皮肤（scripts/make-skins.ps1 生成 PNG，skin.json 手写）----
    assets/skins/default/skin.json
    assets/skins/default/background/bottom-left.png
    assets/skins/default/background/bottom-middle.png
    assets/skins/default/background/bottom-right.png
    assets/skins/default/background/top-left.png
    assets/skins/default/background/top-middle.png
    assets/skins/default/background/top-right.png
    assets/skins/light/skin.json
    assets/skins/light/background/bottom-left.png
    assets/skins/light/background/bottom-middle.png
    assets/skins/light/background/bottom-right.png
    assets/skins/glass/skin.json
    assets/skins/glass/background/bottom-left.png
    assets/skins/glass/background/bottom-middle.png
    assets/skins/glass/background/bottom-right.png
    assets/skins/minimal/skin.json
)

# ---- 聚合目标：一次跑完全部 ctest（对齐 qBittorrent 的 `--target check` 习惯） ----
add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    USES_TERMINAL
    COMMENT "ctest: 运行全部测试（-L unit / -L widget / -L desktop 可分层）"
)

# ---- 主程序 ----
# ---- 模块库：每个 src/ 子目录一个 STATIC 库，依赖方向由 target_link_libraries 强制 ----
# 根文件只做「装配」：新增文件写进各自模块的 CMakeLists.txt，不再改这里
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/MyDockModule.cmake)
add_subdirectory(src/core)
# ipc：dock 与辅助进程共用的进程间通信层（共享内存帧缓冲布局与读写接口）
add_subdirectory(src/ipc)
# wallpaper：启动台背景的格式解析、来源判定、解码与渲染抽象
add_subdirectory(src/wallpaper)
add_subdirectory(src/dock)
add_subdirectory(src/render)
add_subdirectory(src/launcher)
add_subdirectory(src/win)
add_subdirectory(src/widgets)
add_subdirectory(src/ui)
# 卸载自定义动作 DLL：不链接 Qt，只给 MSI 用（见 src/installer/CMakeLists.txt）
add_subdirectory(src/installer)

qt_add_executable(my_dock
    src/main.cpp
    # launcher：启动台数据层，只依赖 QtCore（扫描 / 过滤 / 分页 / 设置落盘）
    # launcher：启动台「用户条目」数据层（值类型 / JSON 编解码 / 内存模型 / 配置落盘）
    # render：皮肤数据契约与数据层（JSON 校验 / 皮肤加载 / 当前皮肤与热加载）
    # render：皮肤绘制层（三段式背景 / 悬停 / 间隔符 / 运行点，位图缓存）
    # ---- dock 侧的宿主监督、快捷键与桌面图标 ----
    # 这些文件是 dock 进程与宿主之间的「控制面」：WidgetHostSupervisor 用 QProcess 拉起并监督
    # my_dock_widgets.exe，ipc::ProtocolChannel / ipc::FrameCodec 走命名管道，WidgetStore 只用来
    # 读屏幕信息。宿主端的会话与窗口框架在下面的 my_dock_widgets 目标里，两边不复用实现。
    # 启动台条目自己的图标设置：预览 / 改目标 / 修正图标 / 内置图标库（通用选择器复用）
    # 启动台外观设置面板：网格 / 图标 / 背景 / 翻页，改动即时交给调用方（不落盘）
)

target_include_directories(my_dock PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)

target_link_libraries(my_dock PRIVATE
    my_dock_ui
    my_dock_launcher
    my_dock_win
    my_dock_widgets_proto
    my_dock_core
    my_dock_docklayer
    my_dock_render
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Concurrent
    # QLocalServer / QLocalSocket 在 Network 模块里：KDSingleApplication 的单实例锁与
    # 到宿主的命名管道都用它。dock 不创建 QNetworkAccessManager（见上方 Qt 段的判据）。
    Qt6::Network
    KDAB::kdsingleapplication
    PowrProf
    dwmapi
    # DesktopIcons 用 COM（IShellWindows / IFolderView）切换桌面图标显隐
    ole32
    # ShellIcons 用 ExtractIconExW 枚举多图标（该库也在 MSVC 默认链接集里，显式写出依赖）
    shell32
)

# 单配置生成器（Ninja）：产物直接落在 build/<preset>/my_dock.exe，脚本按此路径定位
set_target_properties(my_dock PROPERTIES
    WIN32_EXECUTABLE TRUE
    OUTPUT_NAME "my_dock"
)

# ---- exe 图标与版本信息 ----
# 多尺寸 ICO 构建时生成（scripts/make-app-icon.ps1），经 .rc 嵌入；开始菜单 / 桌面快捷方式
# 与资源管理器都显示这个图标。MSI 产品图标复用同一份 ICO（见 cmake/Package.cmake）。
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/AppIcon.cmake)
mydock_add_app_resources(TARGET my_dock DESCRIPTION "my_dock Windows 桌面 Dock")

# ---- 资源 ----
# FILE 清单在文件开头定义成 MYDOCK_APP_ASSETS，由 dock 与宿主两个目标共用。
qt_add_resources(my_dock "app_assets"
    PREFIX "/"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets"
    FILES ${MYDOCK_APP_ASSETS}
)

# ---- Qt 运行时插件 ----
# vcpkg 的 applocal 部署只复制 DLL，不复制插件目录；这里按当前配置（Debug/Release）
# 把平台、样式、图像格式与 TLS 后端插件复制到产物目录，保证 build/<preset>/ 下的
# my_dock.exe / my_dock_widgets.exe 可以直接双击运行。
# 脚本同时还负责把插件自己的第三方依赖（如 imageformats/qjpeg 依赖的 jpeg62.dll）
# 一起带进产物目录，否则启动台壁纸解码 JPEG 会静默失败。
# tls 插件是天气 HTTPS 的后端（tls/qschannelbackend.dll），宿主需要它。
function(mydock_deploy_qt_plugins target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND}
                "-DQT_CORE_DLL=$<TARGET_FILE:Qt6::Core>"
                "-DTARGET_DIR=$<TARGET_FILE_DIR:${target}>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/DeployQtPlugins.cmake"
        COMMENT "部署 Qt 插件及其依赖 DLL（platforms / styles / imageformats / tls）")
endfunction()

mydock_deploy_qt_plugins(my_dock)

# ---- 小部件宿主（my_dock_widgets.exe）----
# 契约见 docs/widget-host.md §1：全部小部件跑在这一个宿主进程里，由 dock 用 QProcess
# 拉起并监督；它必须与 my_dock.exe 同目录（WidgetHostSupervisor 按同目录找可执行文件）。
# 为什么单开目标而不并进 my_dock：宿主是独立进程，崩溃隔离、心跳与重启预算都依赖进程边界；
# 它也是全仓库唯一做互联网请求的目标（天气，见 scripts/offline-check.ps1 的白名单）。
# 源文件列表里不能缺内置小部件：它们靠各 .cpp 里的静态 WidgetRegistrar 注册，
# 漏一个该类型在宿主里就「存在但创建失败」。
qt_add_executable(my_dock_widgets
    src/widgethost/main.cpp
    # Win32 数据源
    # 音频采集：AudioCallbackGuard 是「回调使能 + 在途回调计数」的同步原语，
    # AudioLoopback / AudioLoopbackWorker 都依赖它，必须一起编进本目标
    # 皮肤加载：宿主按 skin id 自行加载 :/skins/<id>（不依赖 dock 的 SkinManager）
    src/render/SkinJson.cpp
    src/render/SkinLoader.cpp
)

target_include_directories(my_dock_widgets PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)

# 链接库按实际用到的 API 逐个说明，避免「照着别的目标抄一遍」：
# - Qt6::Network：天气的 QNetworkAccessManager 与 HTTPS（tls 插件在产物目录里）
# - Iphlpapi：SystemStats 的 GetIfTable2 / FreeMibTable
# - Ole32 / Uuid：WASAPI 与 IMMNotificationClient 的 COM（CoCreateInstance / 接口 IID）
# - Avrt：AudioLoopbackWorker 的 MMCSS 线程优先级（AvSetMmThreadCharacteristicsW）
# - windowsapp：SystemLocation 的 C++/WinRT（Ro* 入口）
# 内置小部件靠各 .cpp 里的静态 WidgetRegistrar 注册；静态库只按被引用符号拉取目标文件，
# 没有外部引用的 items/*.cpp 会被丢弃，宿主注册表因此为空（widget.add 报 unknown_type）。
# 这里对宿主整个库做 whole-archive，保证 8 个 WidgetRegistrar 都被链接进来。
if (MSVC)
    target_link_options(my_dock_widgets PRIVATE
        "/WHOLEARCHIVE:$<TARGET_FILE_NAME:my_dock_widgets_host>"
    )
endif()

target_link_libraries(my_dock_widgets PRIVATE
    my_dock_widgets_host
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    Iphlpapi
    Ole32
    Uuid
    Avrt
    windowsapp
)

# 与 my_dock 同目录同名规则：WidgetHostSupervisor 用 QCoreApplication::applicationDirPath()
# 拼 my_dock_widgets.exe，因此 OUTPUT_NAME 必须固定，不能随构建配置变。
set_target_properties(my_dock_widgets PROPERTIES
    WIN32_EXECUTABLE TRUE
    OUTPUT_NAME "my_dock_widgets"
)
mydock_add_app_resources(TARGET my_dock_widgets DESCRIPTION "my_dock 小部件宿主")

# 宿主也要自己的资源：SkinLoader 查 :/skins/<id>，items 查 :/icons/ui/*。
qt_add_resources(my_dock_widgets "app_assets"
    PREFIX "/"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets"
    FILES ${MYDOCK_APP_ASSETS}
)

# 宿主也要 platforms 与 tls 插件，否则它自己起不来、天气也连不上 HTTPS。
mydock_deploy_qt_plugins(my_dock_widgets)

# 三个目标都把 Qt 插件与依赖 DLL 部署到**同一个** build/<preset>/ 目录，POST_BUILD 之间
# （以及 vcpkg z-applocal 之间）会并行抢同一批文件：Release 实测出现过
# 「file COPY cannot set permissions on imageformats/qico.dll: Permission denied」。
# 用 add_dependencies 把三个目标的链接与部署串成 dock → 宿主 → 壁纸辅助进程，顺序固定、
# 不再互相覆盖。
add_dependencies(my_dock_widgets my_dock)

# ---- 壁纸辅助进程（my_dock_wallpaper.exe）----
# 契约见 docs/wallpaper-host.md：视频与 Wallpaper Engine 场景在这个独立进程里解码 / 渲染，
# 帧经共享内存交给 dock。FFmpeg / Vulkan / glslang 只链进本目标（经 media / scene 模块的
# PRIVATE_DEPS），dock 不链接它们；解码器或驱动崩溃只会让本进程退出，由 dock 退避重启。
# 必须与 my_dock.exe 同目录：WallpaperHostSupervisor 按同目录找可执行文件。
qt_add_executable(my_dock_wallpaper
    src/wallpaperhost/main.cpp
    # 共享纹理环：窗口呈现方式下把缩放结果写进共享 NT 句柄纹理
    src/wallpaperhost/BackdropTextureRing.cpp
    src/wallpaperhost/BackdropTextureRing.hpp
    # 诊断窗口：MYDOCK_BACKDROP_WINDOW=1 时呈现视频帧并统计呈现节奏
    src/wallpaperhost/BackdropWindowProbe.cpp
    src/wallpaperhost/BackdropWindowProbe.hpp
    src/wallpaperhost/AudioChannel.cpp
    src/wallpaperhost/AudioChannel.hpp
    src/wallpaperhost/EmbeddedVideo.cpp
    src/wallpaperhost/EmbeddedVideo.hpp
    src/wallpaperhost/FrameProducer.cpp
    src/wallpaperhost/FrameProducer.hpp
    src/wallpaperhost/PublishPacer.cpp
    src/wallpaperhost/PublishPacer.hpp
    src/wallpaperhost/WallpaperHostSession.cpp
    src/wallpaperhost/WallpaperHostSession.hpp
)

target_include_directories(my_dock_wallpaper PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)

# 只用 QCoreApplication + QImage：不链接 Widgets，进程里没有窗口。
# my_dock_win_audio 只含 WASAPI 封装与 COM 小工具（不带 Widgets），壁纸音轨在这里出声。
target_link_libraries(my_dock_wallpaper PRIVATE
    my_dock_ipc
    my_dock_wallpaper_client
    my_dock_wallpaper_common
    my_dock_wallpaper_source
    my_dock_wallpaper_media
    my_dock_wallpaper_scene
    my_dock_wallpaper_format
    my_dock_core
    my_dock_win_audio
    # 诊断窗口：D3D11 flip-model swapchain 与 DirectComposition（d3d11 / dxgi / dcomp
    # 由 Windows SDK 提供），共享纹理环另需 d3d11 / dxgi
    d3d11
    dxgi
    dcomp
    dwmapi
    Qt6::Core
    Qt6::Gui
    Qt6::Network
)

set_target_properties(my_dock_wallpaper PROPERTIES
    WIN32_EXECUTABLE TRUE
    OUTPUT_NAME "my_dock_wallpaper"
)
mydock_add_app_resources(TARGET my_dock_wallpaper DESCRIPTION "my_dock 壁纸辅助进程")

# QImage 读写 PNG / JPEG 之外不需要插件；platforms 插件让 QGuiApplication 之外的 Qt 调用
# 行为与另外两个进程一致，部署顺序排在宿主之后，避免并行抢同一批文件
mydock_deploy_qt_plugins(my_dock_wallpaper)
add_dependencies(my_dock_wallpaper my_dock_widgets)

# ---- 测试 ----
enable_testing()
add_subdirectory(tests)

# ---- 打包（CPack：ZIP 便携包 + WiX MSI 安装包）----
# 放在最后：include(CPack) 之前的所有 install()/CPack 变量都会生效。
include(cmake/Package.cmake)
