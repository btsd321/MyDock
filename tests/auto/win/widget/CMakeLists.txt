# 需要 QWidget/QGuiApplication、不依赖真实桌面的用例；label=widget 自动注入无头平台（minimal）。

mydock_add_tests_in_dir(
    LIBS     my_dock_win
    LABELS   widget
    # TestShortcut.hpp（测试专用 .lnk 创建工具）在 tests/support 下
    INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
)