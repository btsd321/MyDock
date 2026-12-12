# dock 主窗口：会创建真实窗口、注册全局热键并接管屏幕边缘，属真实桌面依赖，
# 只能在 Windows 沙盒里跑；用例内部另按 MYDOCK_GUI_TESTS 门控。
#
# 这里按原清单独编 ui/win 的实现（DockWindow 等文件带 MYDOCK_TESTING 门控接口，
# my_dock_ui 库是不带该宏编的，链库会拿不到测试钩子），因此不链 my_dock_ui。

mydock_add_test(
    NAME       dockwindow
    SOURCES    tst_dockwindow.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinManager.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinPainter.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockAction.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockVisibilityController.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/ModalScope.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWidgetHost.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockAppearanceSync.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockFramePacer.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockDropAnimation.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockDropController.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockItemActions.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockMenuBuilder.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockDesktopIconsController.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockPowerActions.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockFolderMenuController.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockSettingsDialogs.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockSystemActions.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWindow.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWindowInit.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWindowGeometry.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockHoverPreview.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWindowEvents.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWorkAreaController.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWindowDrop.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWindowHost.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockWindowMagnify.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DockItemPainter.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/DropIndicatorPainter.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/FrameTimingProbe.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/IconWarmCache.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MagnifyAnimator.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UrlDropHandler.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadController.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/FolderEditDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/FolderMenu.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/FolderMenuLayout.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/DockSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UiStyle.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/PageHeader.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/SegmentedControl.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/EmptyState.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/AppCenterDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/win/input/StartMenu.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/IconSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/PanelDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuActionIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UrlDropHandler.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UrlDropHandler.hpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindow.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowSlide.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowBackdrop.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowEvents.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowLayout.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowIconWarm.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/BackdropPresenter.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/BackdropPresenterComposition.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/BackdropCompositor.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/CompositionTicker.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowInteraction.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowPaint.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadBackdrop.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowActions.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItemJson.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadGrid.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItems.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItemsStore.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/IconPickerDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadIconSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/BackgroundSettingsSection.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/ShellIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dock/ThumbnailView.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/WindowDragMover.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/IconFile.cpp
               # ThumbnailView 的悬停放大走统一动画器：本目标不链 my_dock_ui，
               # 必须自己重编 MagnifyAnimator.cpp（也是 MYDOCK_TESTING 版本）
               ${CMAKE_SOURCE_DIR}/src/ui/common/MagnifyAnimator.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetHostSupervisor.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetHostConnection.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetStore.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/detail/WidgetStoreSupport.cpp
               ${CMAKE_SOURCE_DIR}/src/widgets/host/WidgetDataStorage.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/AppBar.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/DesktopIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/DesktopIconsGuard.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/DesktopWallpaper.cpp
               ${CMAKE_SOURCE_DIR}/src/win/input/GlobalHotkey.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/IconLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/PowerActions.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/RecycleBin.cpp
               ${CMAKE_SOURCE_DIR}/src/win/input/RunningApps.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/Shortcut.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/WindowBackdrop.cpp
               ${CMAKE_SOURCE_DIR}/src/core/RunningMatch.cpp
    LIBS       my_dock_testlib_ui dcomp d3d11 dxgi
               my_dock_docklayer
               my_dock_launcher
               my_dock_widgets_proto
               Qt6::Widgets
               Qt6::Gui
               Qt6::Network
               ole32
    # TestShortcut.hpp（测试专用 .lnk 创建工具）在 tests/support 下
    INCLUDES   ${CMAKE_SOURCE_DIR}/tests/support
    # 启动台条目图标来自 :/icons/app/launchpad.png，必须带上应用资源
    APP_ASSETS ON
    LABELS     desktop
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB    OFF
)
# LaunchPadWindow 会调 platformWindowResource：desktop 层同样重编该源文件
get_filename_component(_mydock_qt_prefix "${Qt6Gui_DIR}/../.." ABSOLUTE)
target_sources(tst_dockwindow PRIVATE
    ${CMAKE_SOURCE_DIR}/src/ui/launchpad/PlatformNativeBridge.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadContentOverlay.cpp)
target_include_directories(tst_dockwindow PRIVATE
    "${_mydock_qt_prefix}/include/Qt6/QtGui/${Qt6Gui_VERSION}/QtGui")
# 启动台控制器会用到壁纸 client 的宿主监督与播放器实现（本目标不链 my_dock_ui）
target_link_libraries(tst_dockwindow PRIVATE my_dock_wallpaper_client)
