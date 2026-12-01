# my_dock_win：Win32 封装层（图标 / 快捷方式 / 电源 / 回收站 / 运行窗口 / 热键 / 桌面）。
#
# 平台链接项（dwmapi / ole32 / shell32 / PowrProf）全部收在这个模块，根 CMakeLists 不再关心：
# 谁要用这一层，链接 my_dock_win 即可。

add_library(my_dock_win STATIC
    # 公共小工具：COM 套间守卫、Win32 错误码与 HRESULT 文本
    common/ComApartment.cpp
    common/ComApartment.hpp
    common/Win32ErrorText.cpp
    common/Win32ErrorText.hpp
    system/AppBar.cpp
    system/AppBar.hpp
    system/AutoStart.cpp
    system/AutoStart.hpp
    system/InstallerOptions.cpp
    system/InstallerOptions.hpp
    shell/DesktopIcons.cpp
    shell/DesktopIcons.hpp
    shell/DesktopIconsGuard.cpp
    shell/DesktopIconsGuard.hpp
    system/DesktopWallpaper.cpp
    system/DesktopWallpaper.hpp
    input/GlobalHotkey.cpp
    input/GlobalHotkey.hpp
    shell/IconLoader.cpp
    shell/IconLoader.hpp
    system/PowerActions.cpp
    system/PowerActions.hpp
    shell/RecycleBin.cpp
    shell/RecycleBin.hpp
    input/RunningApps.cpp
    input/RunningApps.hpp
    shell/ShellIcons.cpp
    shell/ShellIcons.hpp
    shell/Shortcut.cpp
    shell/Shortcut.hpp
    shell/Taskbar.cpp
    shell/Taskbar.hpp
    input/StartMenu.cpp
    system/WallpaperEngineProbe.cpp
    system/WallpaperEngineProbe.hpp
    system/WindowBackdrop.cpp
    system/WindowBackdrop.hpp
    # 宿主进程用的系统数据源：电池、系统统计、定位、音频回环。
    # 宿主与测试共用这里的实现（静态库只抽取被引用的对象）。
    audio/AudioCallbackGuard.cpp
    audio/AudioCallbackGuard.hpp
    audio/AudioDeviceWatcher.cpp
    audio/AudioLoopback.cpp
    audio/AudioLoopback.hpp
    audio/AudioLoopbackWorker.cpp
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
    # AudioLoopback 用 WASAPI 回环，Avrt 设线程优先级
    Avrt
)
