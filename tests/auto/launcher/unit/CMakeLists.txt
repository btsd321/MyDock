# launcher 的纯逻辑用例：网格几何、用户条目、索引与分页。
# LaunchPadModel 的 setScanRootsForTesting / setEntriesForTesting / launchCount
# 由 MYDOCK_TESTING 门控，模块库不带该宏，因此额外把该文件编进每个用例。
mydock_add_tests_in_dir(
    LIBS       my_dock_launcher
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/launcher/LaunchPadModel.cpp
    INCLUDES   ${CMAKE_SOURCE_DIR}/tests/support
    LABELS     unit
)