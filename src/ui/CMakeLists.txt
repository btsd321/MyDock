# my_dock_ui：界面层（窗口、对话框、菜单、绘制协调）。
#
# 依赖方向由目标表达：ui 依赖 dock 布局层 / render / win / launcher / core，
# 反向依赖（core 或 win 反过来 include ui）在编译期就会失败。
#
# 子域划分：
#   dock/      DockWindow 家族、动作表与菜单构建、可见性状态机、小部件宿主缓存、缩略图
#   launchpad/ 启动台窗口与控制器、启动台设置/图标设置对话框
#   dialogs/   应用中心、Dock 设置、快捷键、图标选择、图标设置、文件夹编辑
#   common/    菜单主题与图标、面板对话框外壳、帧计时探针、图标预热缓存、文件夹子菜单

add_library(my_dock_ui STATIC
    dock/DockAction.cpp
    dock/DockAction.hpp
    dock/DockAppearanceSync.cpp
    dock/DockAppearanceSync.hpp
    dock/DockFramePacer.cpp
    dock/DockDropAnimation.cpp
    dock/DockDropController.cpp
    dock/DockDropController.hpp
    dock/DockDropAnimation.hpp
    dock/DockFramePacer.hpp
    dock/DockItemActions.cpp
    dock/DockItemActions.hpp
    dock/DockItemPainter.cpp
    dock/DockItemPainter.hpp
    dock/DockMenuBuilder.cpp
    dock/DockMenuBuilder.hpp
    dock/DockDesktopIconsController.cpp
    dock/DockDesktopIconsController.hpp
    dock/DockPowerActions.cpp
    dock/DockPowerActions.hpp
    dock/DockFolderMenuController.cpp
    dock/DockFolderMenuController.hpp
    dock/DockSettingsDialogs.cpp
    dock/DockSettingsDialogs.hpp
    dock/DockSystemActions.cpp
    dock/DockSystemActions.hpp
    dock/DockVisibilityController.cpp
    dock/ModalScope.cpp
    dock/ModalScope.hpp
    dock/DockVisibilityController.hpp
    dock/DockWidgetHost.cpp
    dock/DockWidgetHost.hpp
    dock/DockWorkAreaController.cpp
    dock/DockWorkAreaController.hpp
    dock/DockWindow.cpp
    dock/DockWindowInit.cpp
    dock/DockWindowGeometry.cpp
    dock/DockHoverPreview.cpp
    dock/DockHoverPreview.hpp
    dock/DockWindowEvents.cpp
    dock/DockWindow.hpp
    dock/DockWindow_p.hpp
    dock/DockWindowDrop.cpp
    dock/DockWindowHost.cpp
    dock/DockWindowMagnify.cpp
    dock/DropIndicatorPainter.cpp
    dock/DropIndicatorPainter.hpp
    dock/ThumbnailView.cpp
    dock/ThumbnailView.hpp
    launchpad/LaunchPadContentOverlay.cpp
    launchpad/LaunchPadContentOverlay.hpp
    launchpad/PlatformNativeBridge.cpp
    launchpad/PlatformNativeBridge.hpp
    launchpad/BackdropCompositor.cpp
    launchpad/BackdropCompositor.hpp
    launchpad/CompositionTicker.cpp
    launchpad/CompositionTicker.hpp
    launchpad/LaunchPadBackdrop.cpp
    launchpad/LaunchPadBackdrop.hpp
    launchpad/LaunchPadController.cpp
    launchpad/LaunchPadController.hpp
    launchpad/LaunchPadIconSettingsDialog.cpp
    launchpad/LaunchPadIconSettingsDialog.hpp
    launchpad/BackgroundSettingsSection.cpp
    launchpad/BackgroundSettingsSection.hpp
    launchpad/LaunchPadSettingsDialog.cpp
    launchpad/LaunchPadSettingsDialog.hpp
    launchpad/BackdropPresenter.cpp
    launchpad/BackdropPresenterComposition.cpp
    launchpad/BackdropPresenter.hpp
    launchpad/LaunchPadWindow.cpp
    launchpad/LaunchPadWindowSlide.cpp
    launchpad/LaunchPadWindowBackdrop.cpp
    launchpad/LaunchPadWindowEvents.cpp
    launchpad/LaunchPadWindowLayout.cpp
    launchpad/LaunchPadWindowIconWarm.cpp
    launchpad/detail/WindowPresentation.hpp
    launchpad/LaunchPadWindow.hpp
    launchpad/LaunchPadWindow_p.hpp
    launchpad/LaunchPadWindowInteraction.cpp
    launchpad/LaunchPadWindowPaint.cpp
    launchpad/LaunchPadWindowActions.cpp
    dialogs/AppCenterDialog.cpp
    dialogs/AppCenterDialog.hpp
    dialogs/DockSettingsDialog.cpp
    dialogs/DockSettingsDialog.hpp
    dialogs/FolderEditDialog.cpp
    dialogs/FolderEditDialog.hpp
    dialogs/IconPickerDialog.cpp
    dialogs/IconPickerDialog.hpp
    dialogs/IconSettingsDialog.cpp
    dialogs/IconSettingsDialog.hpp
    dialogs/EmptyState.cpp
    dialogs/EmptyState.hpp
    common/PageHeader.cpp
    common/PageHeader.hpp
    common/SegmentedControl.cpp
    common/SegmentedControl.hpp
    common/UiStyle.cpp
    common/UiStyle.hpp
    common/FrameTimingProbe.cpp
    common/FrameTimingProbe.hpp
    common/FolderMenu.cpp
    common/FolderMenu.hpp
    common/FolderMenuEntry.hpp
    common/FolderMenuLayout.cpp
    common/FolderMenuLayout.hpp
    common/IconFile.cpp
    common/IconFile.hpp
    common/IconWarmCache.cpp
    common/IconWarmCache.hpp
    common/MagnifyAnimator.cpp
    common/MagnifyAnimator.hpp
    common/MenuActionIcons.cpp
    common/MenuActionIcons.hpp
    common/MenuTheme.cpp
    common/MenuTheme.hpp
    common/PanelDialog.cpp
    common/PanelDialog.hpp
    common/UrlDropHandler.cpp
    common/UrlDropHandler.hpp
    common/WindowDragMover.cpp
    common/WindowDragMover.hpp
)

# 背景 quad 的着色器：qsb 在构建期编译成 .qsb 并作为资源打进 my_dock_ui
qt_add_shaders(my_dock_ui "backdrop_shaders"
    PREFIX "/shaders"
    FILES
        launchpad/shaders/backdrop.vert
        launchpad/shaders/backdrop.frag
)

target_include_directories(my_dock_ui PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

# QRhi 头位于 Qt 的私有包含路径下（QRhiWidget::render() 的签名用到 QRhiCommandBuffer）
get_filename_component(_mydock_qt_prefix "${Qt6Gui_DIR}/../.." ABSOLUTE)
target_include_directories(my_dock_ui PRIVATE
    "${_mydock_qt_prefix}/include/Qt6/QtGui/${Qt6Gui_VERSION}/QtGui")

target_link_libraries(my_dock_ui PUBLIC
    my_dock_core
    my_dock_docklayer
    my_dock_render
    my_dock_launcher
    my_dock_win
    my_dock_widgets_proto
    # 启动台背景：来源判定 / 值类型 / 播放器接口在 common，宿主监督与播放器实现在 client
    my_dock_wallpaper_common
    my_dock_wallpaper_client
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Concurrent
    Qt6::Network
    # CompositionTicker 用 DwmFlush() 等桌面合成（dwmapi.lib）
    Dwmapi
    dcomp
    d3d11
    dxgi
)
