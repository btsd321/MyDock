# my_dock 的 Windows 平台插件（windowsdcomp）
#
# 源码是 Qt 官方的 qtbase 6.11.2（与 vcpkg 的 qtbase 同一份归档，命中下载缓存时零网络），
# 我们的改动以 patch 形式应用，新增的 qwindowsdcomp.{h,cpp} 随 port 一起分发。
# 编译只做插件本身：上游的 CMakeLists.txt 依赖 Qt 的构建设施，这里用本目录的脚本取代。

vcpkg_download_distfile(
    ARCHIVE
    URLS "https://download.qt.io/official_releases/qt/6.11/6.11.2/submodules/qtbase-everywhere-src-6.11.2.tar.xz"
         "https://mirrors.ocf.berkeley.edu/qt/official_releases/qt/6.11/6.11.2/submodules/qtbase-everywhere-src-6.11.2.tar.xz"
    FILENAME "qtbase-everywhere-src-6.11.2.tar.xz"
    SHA512 8dc4dbb4b3aac9e478361193ed8f8540dc70f1c22f25c91bdc5b6e6e574ea7f8c228800bc54e9a527baaa3334d106b4ecd882d05dc61ab7dcc4cdbe7b4fdb715
)

vcpkg_extract_source_archive(
    SOURCE_PATH
    ARCHIVE "${ARCHIVE}"
    PATCHES
        "${CMAKE_CURRENT_LIST_DIR}/patches/windowsdcomp.patch"
)

# 新增文件与构建脚本：patch 只改上游已有文件
file(COPY "${CMAKE_CURRENT_LIST_DIR}/qwindowsdcomp.h"
          "${CMAKE_CURRENT_LIST_DIR}/qwindowsdcomp.cpp"
     DESTINATION "${SOURCE_PATH}/src/plugins/platforms/windows")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" DESTINATION "${SOURCE_PATH}")

vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}")
vcpkg_cmake_install()

# 只保留插件 DLL
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/include" "${CURRENT_PACKAGES_DIR}/debug/include")

# 许可：官方归档里带完整 LICENSES/
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSES/LGPL-3.0-only.txt")
