# my_dock 的 Windows 平台插件：源码来自 fork 的 my_dock 分支（只含插件源码与许可文本，
# 由 .agents 之外的 fork 仓库维护），用本目录的 CMakeLists.txt 编成 qwindowsdcomp.dll。
#
# 更新流程：在 fork 上提交 → 用 scripts/bump-platform-plugin.ps1 更新 REF/SHA512。

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO btsd321/qtbase
    REF df5aeb824b11b4644943d00e02a5a0830ff80843
    SHA512 2de94df9a0b2cf6fc728249f33614f1e69f696a1499d24fa7a4ad11cffeca379f9e66395db9629dd6ce86a2cb106e2d71f8dfae4bdb37e5ea4c5fa35aea8af1b
    HEAD_REF my_dock
)

# fork 的源码包不带 CMake 构建描述（上游的 CMakeLists.txt 依赖 Qt 自己的构建系统），
# 把 port 里的构建脚本放进去
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" DESTINATION "${SOURCE_PATH}")

vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS -DCMAKE_PREFIX_PATH="${CURRENT_INSTALLED_DIR}")
vcpkg_cmake_install()

# 只保留插件 DLL：源码包里的其它文件不属于运行时
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/include" "${CURRENT_PACKAGES_DIR}/debug/include")

# 许可：fork 内保留上游 LICENSES/，按 vcpkg 约定登记版权文件
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSES/LGPL-3.0-only.txt")
