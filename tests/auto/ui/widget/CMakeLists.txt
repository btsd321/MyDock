mydock_add_test(
    NAME    uikit
    SOURCES tst_uikit.cpp
    LIBS    my_dock_ui
    LABELS  widget
    TESTLIB OFF
)
# 本目录的用例都需要逐条声明（有的要 MODULE_SRC 才能拿到 MYDOCK_TESTING 门控的接口），
# 因此不用 mydock_add_tests_in_dir 的目录级自动注册。

mydock_add_test(
    NAME    launchpadbackdrop
    SOURCES tst_launchpadbackdrop.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadBackdrop.cpp
    LIBS    my_dock_ui
    LABELS  widget
    TESTLIB OFF
)

mydock_add_test(
    NAME    modalscope
    SOURCES tst_modalscope.cpp
    LIBS    my_dock_ui
    LABELS  widget
    TESTLIB OFF
)

mydock_add_test(
    NAME    dockaction
    SOURCES tst_dockaction.cpp
    LIBS    my_dock_ui
    LABELS  widget
    TESTLIB OFF
)

mydock_add_test(
    NAME    dockappearancesync
    SOURCES tst_dockappearancesync.cpp
    LIBS    my_dock_ui
    LABELS  widget
    TESTLIB OFF
)

mydock_add_test(
    NAME    dockitemactions
    SOURCES tst_dockitemactions.cpp
    LIBS    my_dock_ui
    LABELS  widget
    TESTLIB OFF
)

mydock_add_test(
    NAME    dockvisibilitycontroller
    SOURCES tst_dockvisibilitycontroller.cpp
    LIBS    my_dock_ui
    LABELS  widget
    TESTLIB OFF
)

mydock_add_test(
    NAME    dockwidgethost
    SOURCES tst_dockwidgethost.cpp
    LIBS    my_dock_ui
    LABELS  widget
    TESTLIB OFF
)

# 文件夹菜单的外部拖入：FolderMenu 自己装 UrlDropHandler，松手只发 childPathsDropped，
# 写模型留给 DockWindow。这里重编 FolderMenu.cpp 与处理器，不 show 窗口，无桌面依赖。
mydock_add_test(
    NAME    foldermenu
    SOURCES tst_foldermenu.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/common/FolderMenu.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UrlDropHandler.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/IconLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/RecycleBin.cpp
    LIBS    my_dock_ui
            Qt6::Widgets
    LABELS  widget
        INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
TESTLIB OFF
)
# 不需要真实桌面的界面用例：动作表、外观记账、条目操作、可见性状态机、宿主缓存。
# 这些用例用 QTEST_MAIN（要 QGuiApplication 才能建 QPixmap），但不开真窗口，
# 因此归 widget 层；helper 会注入无头平台。



# 需要 GUI 门控的对话框与启动台用例：真 QWidget、无真实桌面依赖。
mydock_add_test(
    NAME    appcenterdialog
    SOURCES tst_appcenterdialog.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/dialogs/AppCenterDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/WindowDragMover.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UiStyle.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/PageHeader.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/EmptyState.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/IconLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/RecycleBin.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadModel.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/PinyinTable.cpp
    # 不链 my_dock_ui：本目标直接编译 AppCenterDialog，链静态库会出现两份 moc 元对象
    LIBS    my_dock_core
            my_dock_docklayer
            my_dock_launcher
            my_dock_render
            my_dock_win
            my_dock_widgets_proto
            Qt6::Widgets
            comctl32
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)
mydock_add_test(
    NAME    docksettingsdialog
    SOURCES tst_docksettingsdialog.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/dialogs/DockSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/WindowDragMover.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UiStyle.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/PageHeader.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/SegmentedControl.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               # 快捷键页要用 win::allHotkeyActions / GlobalHotkey::toNative / hotkeyActionTitle
               ${CMAKE_SOURCE_DIR}/src/win/input/GlobalHotkey.cpp
    # 不链 my_dock_ui：本目标直接编译 DockSettingsDialog（带 MYDOCK_TESTING），链库会重复定义
    LIBS    my_dock_core
            my_dock_docklayer
            my_dock_launcher
            my_dock_render
            my_dock_win
            my_dock_widgets_proto
            Qt6::Widgets
            comctl32
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)
mydock_add_test(
    NAME    iconpickerdialog
    SOURCES tst_iconpickerdialog.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/dialogs/IconPickerDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/WindowDragMover.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
    LIBS    my_dock_ui
            Qt6::Widgets
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)

mydock_add_test(
    NAME    iconsettingsdialog
    SOURCES tst_iconsettingsdialog.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/dialogs/IconSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/WindowDragMover.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/PanelDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/IconLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/RecycleBin.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/Shortcut.cpp
    LIBS    my_dock_ui
            Qt6::Widgets
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)

mydock_add_test(
    NAME    foldereditdialog
    SOURCES tst_foldereditdialog.cpp
    LIBS    my_dock_ui
            Qt6::Widgets
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)

mydock_add_test(
    NAME    iconwarmcache
    SOURCES tst_iconwarmcache.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/common/IconWarmCache.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/IconLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/RecycleBin.cpp
    LIBS    my_dock_ui
            Qt6::Concurrent
            Qt6::Widgets
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)

mydock_add_test(
    NAME    launchpadcontroller
    SOURCES tst_launchpadcontroller.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadController.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/IconWarmCache.cpp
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
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuActionIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/IconLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/RecycleBin.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/DesktopWallpaper.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/ShellIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItemJson.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadGrid.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItems.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadItemsStore.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/IconPickerDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadIconSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/PanelDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/SegmentedControl.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UiStyle.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/Shortcut.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/BackgroundSettingsSection.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/WindowDragMover.cpp
    # 不链接 my_dock_ui：本目标带 MYDOCK_TESTING 直接编译 LaunchPadWindow，
    # 再链不带该宏的静态库会出现两套类布局（ODR 冲突，启动即崩）；依赖改链组件库
    LIBS    my_dock_core
            my_dock_launcher
            my_dock_render
            my_dock_win
            Qt6::Concurrent
            Qt6::Widgets
            comctl32
            dcomp
            d3d11
            dxgi
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
        INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
TESTLIB OFF
)

mydock_add_test(
    NAME    launchpadiconsettingsdialog
    APP_ASSETS ON
    SOURCES tst_launchpadiconsettingsdialog.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadIconSettingsDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/PanelDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/Shortcut.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/dialogs/IconPickerDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/ShellIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/WindowDragMover.cpp
    LIBS    my_dock_ui
            Qt6::Widgets
    # TestShortcut.hpp（测试专用 .lnk 创建工具）在 tests/support 下
    INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)

mydock_add_test(
    NAME    launchpadsettingsdialog
    SOURCES tst_launchpadsettingsdialog.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadSettingsDialog.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/launchpad/BackgroundSettingsSection.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/WindowDragMover.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/PanelDialog.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/SegmentedControl.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/UiStyle.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
    LIBS    my_dock_core
            my_dock_launcher
            my_dock_render
            my_dock_win
            Qt6::Widgets
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)

mydock_add_test(
    NAME    launchpadwindow
    SOURCES tst_launchpadwindow.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/IconWarmCache.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadGrid.cpp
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
               ${CMAKE_SOURCE_DIR}/src/win/shell/Shortcut.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowActions.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuActionIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/DesktopWallpaper.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/IconLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/ShellIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/RecycleBin.cpp
    # 不链接 my_dock_ui：本目标带 MYDOCK_TESTING 直接编译 LaunchPadWindow，
    # 再链不带该宏的静态库会出现两套类布局（ODR 冲突，启动即崩）；依赖改链组件库
    LIBS    my_dock_core
            my_dock_launcher
            my_dock_render
            my_dock_win
            Qt6::Concurrent
            Qt6::Widgets
            comctl32
            dcomp
            d3d11
            dxgi
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
        INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
TESTLIB OFF
)

# 启动台动态背景：同 launchpadwindow 一样带 MYDOCK_TESTING 重编 LaunchPadWindow.cpp；
# 探测函数与播放器创建函数经 TestApi 注入，不拉起壁纸辅助进程、不读本机 Wallpaper Engine。
mydock_add_test(
    NAME    launchpaddynamicbackdrop
    SOURCES tst_launchpaddynamicbackdrop.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp
               ${CMAKE_SOURCE_DIR}/src/render/SkinLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/IconWarmCache.cpp
               ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadGrid.cpp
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
               ${CMAKE_SOURCE_DIR}/src/win/shell/Shortcut.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadWindowActions.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuActionIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
               ${CMAKE_SOURCE_DIR}/src/win/system/DesktopWallpaper.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/IconLoader.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/ShellIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/win/shell/RecycleBin.cpp
    LIBS    my_dock_core
            my_dock_launcher
            my_dock_render
            my_dock_win
            Qt6::Concurrent
            Qt6::Widgets
            comctl32
            dcomp
            d3d11
            dxgi
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
    TESTLIB OFF
)
# 放大动画器：光标与强度两根弹簧 → 5ms 精确定时器 → 收敛停表。
# 用例要断言「停表后不再变化」与确定性推进，因此用 MODULE_SRC 让本目标带
# MYDOCK_TESTING 重编 MagnifyAnimator.cpp，才能拿到 tickingForTesting /
# advanceForTesting 这两个观察 / 驱动接口。
mydock_add_test(
    NAME    magnifyanimator
    SOURCES tst_magnifyanimator.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/common/MagnifyAnimator.cpp
    LIBS    my_dock_ui
            Qt6::Widgets
    LABELS  widget
        INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
TESTLIB OFF
)

mydock_add_test(
    NAME    menuactionicons
    APP_ASSETS ON
    SOURCES tst_menuactionicons.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/common/MenuActionIcons.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MenuTheme.cpp
    LIBS    my_dock_ui
            Qt6::Widgets
    # 解码次数观察接口在 tests/support/ui/common/MenuActionIconsTestApi.hpp
    INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
    TESTLIB OFF
)

# 预览条悬停放大：ThumbnailView 在无头平台跳过 DWM 注册，槽矩形、窗口几何、
# 命中测试与动画仍走生产代码。MODULE_SRC 让本目标带 MYDOCK_TESTING 重编
# ThumbnailView.cpp 与它依赖的 MagnifyAnimator.cpp，才能拿到槽矩形 / 悬停槽的观察接口
# 和「接管定时器 + 手动推进弹簧」的确定性驱动接口；
# dwmapi 是 ThumbnailView.cpp 里 Dwm* 调用的链接依赖。
mydock_add_test(
    NAME    thumbnailview
    SOURCES tst_thumbnailview.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/ui/dock/ThumbnailView.cpp
               ${CMAKE_SOURCE_DIR}/src/ui/common/MagnifyAnimator.cpp
    LIBS    my_dock_ui
            dwmapi
            dcomp
            d3d11
            dxgi
            Qt6::Widgets
    LABELS  widget
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
        INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
TESTLIB OFF
)

mydock_add_test(
    NAME    urldrophandler
    SOURCES tst_urldrophandler.cpp
    LIBS    my_dock_ui
            Qt6::Widgets
    LABELS  widget
    TESTLIB OFF
)
# LaunchPadWindow 的「绑定 DComp 背景层」路径会调用 platformWindowResource：测试目标也重编
# LaunchPadWindow.cpp，所以必须一起编 PlatformNativeBridge.cpp（只需要 QPA 私有头，不涉及 D3D）
foreach (_launchpad_target IN ITEMS tst_launchpadwindow tst_launchpaddynamicbackdrop
        tst_launchpadcontroller)
    target_sources(${_launchpad_target} PRIVATE
        ${CMAKE_SOURCE_DIR}/src/ui/launchpad/PlatformNativeBridge.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/launchpad/LaunchPadContentOverlay.cpp)
    get_filename_component(_mydock_qt_prefix "${Qt6Gui_DIR}/../.." ABSOLUTE)
    target_include_directories(${_launchpad_target} PRIVATE
        "${_mydock_qt_prefix}/include/Qt6/QtGui/${Qt6Gui_VERSION}/QtGui")
endforeach()
# 启动台控制器 / 背景播放器会用到壁纸 client 的宿主监督与播放器实现（这些目标不链 my_dock_ui）
foreach (_wallpaper_ui_target IN ITEMS tst_launchpadcontroller tst_launchpadwindow tst_launchpaddynamicbackdrop)
    target_link_libraries(${_wallpaper_ui_target} PRIVATE my_dock_wallpaper_client)
endforeach()
