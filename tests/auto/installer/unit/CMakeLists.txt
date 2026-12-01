# 卸载自定义动作的纯逻辑用例：直接编译 src/installer/UninstallLogic.cpp（它不依赖 Qt，
# 自定义动作 DLL 本身是 SHARED 目标、不能被测试链接）。

mydock_add_tests_in_dir(
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/installer/UninstallLogic.cpp
    LABELS     unit
)
