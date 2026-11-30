# my_dock_uninstall：MSI 卸载自定义动作 DLL（嵌进 MSI 的 Binary 表，不进安装目录）。
#
# 约束：
# - 不链接 Qt、不链接 vcpkg 依赖：DLL 在 msiexec 的自定义动作进程里从临时目录加载，
#   安装目录里的 Qt / VC 运行库此时可能已经删除；
# - CRT 静态链接（/MT），同样是为了不依赖安装目录里的 vcruntime140.dll；
# - 输出到 build/<preset>/installer/：scripts/package.ps1 会把产物目录根下的 *.dll
#   整理进安装包，放在根目录会被误装进去；
# - Debug 也构建，保证改动在日常构建里就能发现编译错误；打包只用 Release 产物。

add_library(my_dock_uninstall SHARED
    UninstallActions.cpp
    UninstallActions.def
    UninstallLogic.cpp
    UninstallLogic.hpp
)

target_include_directories(my_dock_uninstall PRIVATE ${CMAKE_SOURCE_DIR}/src)

target_link_libraries(my_dock_uninstall PRIVATE
    # MsiGetProperty / MsiSetProperty / MsiProcessMessage
    msi
    # 注册表（RegGetValueW / RegDeleteTreeW）
    Advapi32
    # SHGetKnownFolderPath、FOLDERID_LocalAppData
    Shell32
    Uuid
    # 恢复桌面图标的 COM 调用
    Ole32
    OleAut32
)

target_compile_definitions(my_dock_uninstall PRIVATE UNICODE _UNICODE)

set_target_properties(my_dock_uninstall PROPERTIES
    OUTPUT_NAME "my_dock_uninstall"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/installer"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/installer"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/installer"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    # 全局开着 AUTOMOC / AUTOUIC / AUTORCC；本目标不链接 Qt，关掉免得 AUTOGEN 报找不到 Qt
    AUTOMOC OFF
    AUTOUIC OFF
    AUTORCC OFF
)
