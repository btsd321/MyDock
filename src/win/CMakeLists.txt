# my_dock_win：Win32 封装层（图标 / 快捷方式 / 电源 / 回收站 / 运行窗口 / 热键 / 桌面）。
#
# 平台链接项（dwmapi / ole32 / shell32 / PowrProf）全部收在这个模块，根 CMakeLists 不再关心：
# 谁要用这一层，链接 my_dock_win 即可。
#
# 拆出两个小目标，是因为壁纸辅助进程（my_dock_wallpaper.exe）需要 audio 与 common，
# 却不该被拖进 Qt6::Widgets：my_dock_win 本身链了 Widgets（图标/菜单等），整包链进去
# 会让一个没有窗口的进程也加载控件库。
#   my_dock_win_common  COM 套间守卫 + Win32 错误文本
#   my_dock_win_audio   WASAPI 封装（回环采集、设备变化监听、渲染输出）

add_library(my_dock_win_common STATIC
    common/ComApartment.cpp
    common/PlatformPlugin.cpp
    common/PlatformPlugin.hpp
    common/ComApartment.hpp
    common/Win32ErrorText.cpp
    common/Win32ErrorText.hpp
)

target_include_directories(my_dock_win_common PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_win_common PUBLIC
    Qt6::Core
    # CoInitializeEx / CoCreateInstance / CoTaskMemFree
    ole32
)

add_library(my_dock_win_audio STATIC
    audio/AudioCallbackGuard.cpp
    audio/AudioCallbackGuard.hpp
    audio/AudioDeviceWatcher.cpp
    audio/AudioDeviceWatcher.hpp
    audio/AudioLoopback.cpp
    audio/AudioLoopback.hpp
    audio/AudioLoopbackWorker.cpp
    audio/AudioRender.cpp
    audio/AudioRender.hpp
)

target_link_libraries(my_dock_win_audio PUBLIC
    my_dock_win_common
    Qt6::Core
    # WASAPI（IAudioClient / IAudioRenderClient / IMMDeviceEnumerator）
    ole32
    # MMCSS：音频线程进 Pro Audio 优先级
    Avrt
    # CLSID_MMDeviceEnumerator / IID_IAudioClient 等 GUID
    Uuid
)

add_library(my_dock_win STATIC
    system/AppBar.cpp
    system/AppBar.hpp
    system/AutoStart.cpp
    system/AutoStart.hpp
    system/InstallerOptions.cpp
    system/InstallerOptions.hpp
    shell/AppLaunch.cpp
    shell/AppLaunch.hpp
    shell/DesktopIcons.cpp
    shell/DesktopIcons.hpp
    shell/DesktopIconsGuard.cpp
    shell/DesktopIconsGuard.hpp
    system/DesktopWallpaper.cpp
    system/DesktopWallpaper.hpp
    system/ForegroundScreen.cpp
    system/ForegroundScreen.hpp
    input/GlobalHotkey.cpp
    input/GlobalHotkey.hpp
    shell/IconLoader.cpp
    shell/IconLoader.hpp
    system/PowerActions.cpp
    system/PowerActions.hpp
    shell/RecycleBin.cpp
    shell/RecycleBin.hpp
    input/RunningApps.cpp
    input/RunningWindows.cpp
    input/RunningApps.hpp
    shell/ShellIcons.cpp
    shell/ShellIcons.hpp
    shell/ShellLaunch.cpp
    shell/ShellLaunch.hpp
    shell/Shortcut.cpp
    shell/Shortcut.hpp
    shell/Taskbar.cpp
    shell/Taskbar.hpp
    input/StartMenu.cpp
    system/WallpaperEngineProbe.cpp
    system/WallpaperEngineProbe.hpp
    system/WindowBackdrop.cpp
    system/WindowBackdrop.hpp
    system/WindowCompositionAttribute.hpp
    # 宿主进程用的系统数据源：电池、系统统计、定位。
    # 宿主与测试共用这里的实现（静态库只抽取被引用的对象）。
    system/LocationCache.cpp
    system/LocationCache.hpp
    system/PowerStatus.cpp
    system/PowerStatus.hpp
    system/SystemLocation.cpp
    system/SystemLocation.hpp
    system/SystemStats.cpp
    system/SystemStats.hpp
)

target_include_directories(my_dock_win PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_win PUBLIC
    my_dock_win_common
    my_dock_win_audio
    my_dock_core
    my_dock_render
    # WallpaperEngineProbe 组装 wallpaper::BackdropProbes（client 只依赖 QtCore / QtGui，无环）
    my_dock_wallpaper_client
    Qt6::Gui
    Qt6::Widgets
    # DesktopIcons 用 COM（IShellWindows / IFolderView）切换桌面图标显隐
    ole32
    # ShellIcons 用 ExtractIconExW 枚举多图标；无叠加取图走 ImageList_GetIcon
    shell32
    comctl32
    # WindowBackdrop / AppBar 用 DWM 与工作区 API
    dwmapi
    # AutoStart 读写 HKCU 的 Run 项（RegGetValueW / RegCreateKeyExW / RegSetValueExW）
    Advapi32
    # PowerStatus 查询电池/电源状态
    PowrProf
    # SystemStats 读网卡计数器（GetIfTable2）、SystemLocation 走 WinRT 定位
    Iphlpapi
    Uuid
    windowsapp
)
