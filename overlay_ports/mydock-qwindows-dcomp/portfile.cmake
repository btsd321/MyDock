# my_dock 的 Windows 平台插件：源码来自 fork 的 my_dock 分支（只含插件源码与许可文本），
# 用本目录的 CMakeLists.txt 编成 qwindowsdcomp.dll。
#
# 源码以 zip 归档固定（REF + SHA512）；vcpkg 会优先命中 downloads 缓存，离线也能构建。
# 更新流程：在 fork 上提交 → 更新下面的 REF/URL/FILENAME/SHA512 → 重新下载并校验。

vcpkg_download_distfile(
    ARCHIVE
    URLS "https://github.com/btsd321/qtbase/archive/ee14fbbf5ec3eadafd3a71b69991841871eb8922.zip"
    FILENAME "qtbase-ee14fbbf5ec3eadafd3a71b69991841871eb8922.zip"
    SHA512 9771db698dfbd07fc399913800bd974b42d5d359ebca87eda2efdbcdc8689cf68f5c31871d3afb2e7dd821e6029596563ea39051397a85f11d4fdb6039b8fd39
)

vcpkg_extract_source_archive(
    SOURCE_PATH
    ARCHIVE "${ARCHIVE}"
)

# fork 的源码包不带 CMake 构建描述（上游的 CMakeLists.txt 依赖 Qt 自己的构建系统），
# 把 port 里的构建脚本放进去
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" DESTINATION "${SOURCE_PATH}")

vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}")
vcpkg_cmake_install()

# 只保留插件 DLL：源码包里的其它文件不属于运行时
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/include" "${CURRENT_PACKAGES_DIR}/debug/include")

# 许可：fork 内保留上游 LICENSES/，按 vcpkg 约定登记版权文件
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSES/LGPL-3.0-only.txt")
