# 真实桌面依赖（AppBar 工作区、壁纸、运行窗口枚举、亚克力背景），只在沙盒里跑。

mydock_add_tests_in_dir(
    LIBS        my_dock_win
    LABELS      desktop
    ENVIRONMENT "MYDOCK_GUI_TESTS=1"
)