# 不需要窗口的 Win32 封装用例（音频回环、桌面图标、热键、电源、定位、系统统计）。

mydock_add_tests_in_dir(
    LIBS   my_dock_win
    INCLUDES ${CMAKE_SOURCE_DIR}/tests/support
    LABELS   unit
)