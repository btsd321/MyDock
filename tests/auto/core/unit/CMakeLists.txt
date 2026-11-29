# core 的纯逻辑用例：不依赖 QtGui / QWidget，毫秒级。
# 链接 my_dock_core（不再重编 src/ 源码），label 由目录语义决定。

mydock_add_tests_in_dir(
    LIBS   my_dock_core
    LABELS unit
)
