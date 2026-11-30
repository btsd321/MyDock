# 打包：ZIP 便携包与 MSI 安装包（CPack）。
#
# 取舍与产物约定见 docs/packaging.md。要点：
# - 运行时文件（两个 exe、Qt/VC DLL、插件目录）由 scripts/package.ps1 先整理到
#   build/<preset>/package/，这里只声明「把这个目录整体装进包」。CPack 的 WIX
#   generator 据此自动生成组件与文件表，不手写 .wxs、也不维护文件清单；
# - 安装范围 perUser：默认 %LOCALAPPDATA%\my_dock，不需要管理员；安装向导仍然带
#   「安装目录」页，用户可以改到别的可写目录（CMake 的 WIX 模板已把
#   WIXUI_INSTALLDIR 指到 INSTALL_ROOT）；
# - 升级用固定 UpgradeCode + MajorUpgrade：新版本覆盖旧版本，同版本可重复安装。
#
# 注意：这里不收集 Qt 运行库。vcpkg 的 Qt 不带 windeployqt（vcpkg issue #43111），
# 部署仍由 vcpkg applocal + cmake/DeployQtPlugins.cmake 与 scripts/pack-runtime.ps1
# 完成；scripts/package.ps1 保证顺序 build → pack-runtime → stage → cpack。

# CPack 在安装阶段才展开 install(DIRECTORY)。先建空目录，这样不带打包步骤的
# `cmake --install` 也能正常跑完，而不是因为源目录不存在直接报错。
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/package")

install(DIRECTORY "${CMAKE_BINARY_DIR}/package/" DESTINATION ".")

set(CPACK_PACKAGE_NAME "my_dock")
set(CPACK_PACKAGE_VENDOR "btsd321")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "my_dock：Windows 桌面 Dock")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "my_dock")
# 产物名同时是 ZIP 的顶层目录名：解压后是 my_dock-<版本>-win64/，不把一堆积木文件
# 撒到当前目录。版本号唯一来源仍是根 CMakeLists 的 project(VERSION)。
set(CPACK_PACKAGE_FILE_NAME "my_dock-${PROJECT_VERSION}-win64")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/package-out")
# 开始菜单快捷方式：显示名;可执行文件名。CPack 会同时生成卸载快捷方式。
set(CPACK_PACKAGE_EXECUTABLES "my_dock;my_dock")
# CPack 的 WIX generator 按扩展名判断 License 是 .txt 还是 .rtf，仓库里的 LICENSE 没有
# 扩展名，直接给它会报「unsupported WiX License file extension」。配置期复制一份
# LICENSE.txt，CPack 会把它自动转成安装向导里的 RTF 许可页。
configure_file("${CMAKE_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/LICENSE.txt" COPYONLY)
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_BINARY_DIR}/LICENSE.txt")

set(CPACK_GENERATOR "ZIP;WIX")

# ---- WiX（MSI）----
# CPack 的 WIX generator 只是 WiX 的前端：需要本机有 wix 4+（dotnet tool），
# 详见 docs/packaging.md「前置工具」。CPACK_WIX_VERSION=4 表示走 .NET 工具链。
set(CPACK_WIX_VERSION "4")
# UpgradeCode 必须在所有版本间保持不变，否则新版本会与旧版本并存而不是覆盖升级。
# 这个值只属于 my_dock，不要改成别的项目生成的 GUID。
set(CPACK_WIX_UPGRADE_GUID "273E17AB-B73B-404E-94F0-6E29E062A1B5")
set(CPACK_WIX_INSTALL_SCOPE "perUser")
# 注意：不要手写 ALLUSERS / MSIINSTALLPERUSER。
# WiX 4 的 Scope="perUser" 生成的组件 keypath 已经是 HKCU；再手写这两个属性会让
# Windows Installer 在启动时按「双作用域包」处理，反而把 ALLUSERS 折叠掉、按机器
# 上下文安装（ARP 写 HKLM、卸载清不掉文件）。纯 per-user 包不需要这两个属性。
# 安装向导：在 WixUI_InstallDir 的流程上，于「目标文件夹」页之后插入「安装选项」页
# （桌面快捷方式、开机自启动）。界面、条件组件与卸载自定义动作都在
# cmake/wix-installer-options.wxs.in 里，经 CPACK_WIX_EXTRA_SOURCES 编进 MSI。
set(CPACK_WIX_UI_REF "MyDockUI_InstallDir")
# 卸载自定义动作 DLL 嵌进 MSI 的 Binary 表：Ninja 单配置生成器下产物位置固定
# （src/installer/CMakeLists.txt），打包前由 scripts/package.ps1 断言它存在。
set(MYDOCK_UNINSTALL_DLL "${CMAKE_BINARY_DIR}/installer/my_dock_uninstall.dll")
configure_file("${CMAKE_SOURCE_DIR}/cmake/wix-installer-options.wxs.in"
               "${CMAKE_BINARY_DIR}/generated/my_dock/wix-installer-options.wxs" @ONLY)
set(CPACK_WIX_EXTRA_SOURCES "${CMAKE_BINARY_DIR}/generated/my_dock/wix-installer-options.wxs")
set(CPACK_WIX_PROGRAM_MENU_FOLDER "my_dock")
# MSI 产品图标（「设置 → 应用」里的图标）复用 exe 嵌入的同一份多尺寸 ICO：构建时由
# cmake/AppIcon.cmake 生成，不入库。WiX 的 Icon 只接受 .ico
set(CPACK_WIX_PRODUCT_ICON "${MYDOCK_APP_ICON}")
# 安装界面语言：取第一个存在的翻译；zh-CN 不可用时回落到 en-US。
set(CPACK_WIX_CULTURES "zh-CN;en-US")
set(CPACK_WIX_PROPERTY_ARPCOMMENTS "Windows 桌面 Dock")
# 允许用户把程序装到自定义目录：把最终目录写进 HKCU，卸载 / 修复时读回来，
# 否则卸载会按默认目录找文件、把自定义目录里的文件留在磁盘上（见补丁文件注释）。
set(CPACK_WIX_PATCH_FILE "${CMAKE_SOURCE_DIR}/cmake/wix-install-location.wxs")

include(CPack)
