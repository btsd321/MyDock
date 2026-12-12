# my_dock_core：纯逻辑层（条目模型、设置与 JSON）。
#
# 只依赖 Qt6::Core：不得出现 QWidget / Win32 类型，这条约束由本文件的目标依赖强制
# （想让 core 用 QtGui，就得在这里显式加依赖，评审时一眼能看见）。

add_library(my_dock_core STATIC
    DockItem.cpp
    DockItem.hpp
    DockModel.cpp
    detail/DockSettingsJson.cpp
    detail/DockSettingsJson.hpp
    DockModel.hpp
    DockSettings.hpp
    DroppedPath.cpp
    DroppedPath.hpp
    ErrorReport.hpp
    JsonFile.hpp
    LaunchTarget.hpp
    PathText.hpp
    RunningMatch.cpp
    RunningMatch.hpp
)

target_include_directories(my_dock_core PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(my_dock_core PUBLIC Qt6::Core)
