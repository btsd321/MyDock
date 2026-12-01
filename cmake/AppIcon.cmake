# 应用图标与版本资源：多尺寸 ICO + VERSIONINFO，经 .rc 嵌入 exe。
#
#   mydock_add_app_resources(
#       TARGET      my_dock                     # 要嵌入资源的可执行目标
#       DESCRIPTION "my_dock Windows 桌面 Dock"  # 文件属性里的「文件说明」
#   )
#
# 约定：
# - ICO 由 scripts/make-app-icon.ps1 从 assets/icons/app/app-launcher.png 生成到
#   ${CMAKE_BINARY_DIR}/generated/my_dock/app.ico，不入库；三个 exe（my_dock、
#   my_dock_widgets、my_dock_wallpaper）与 MSI 产品图标共用这一份；
# - 生成在构建阶段做（add_custom_command），源 PNG 或脚本改动后自动重新生成；
# - 版本号取 project(VERSION)，与 core::appVersion() 同源；
# - 图标资源 ID 固定为 1：Shell 取 exe 图标时用第一个图标组，快捷方式与 MSI 的
#   Shortcut 都引用 exe 本身的这个图标。

include_guard(GLOBAL)

# 脚本含中文，必须用 PowerShell 7（pwsh）执行：Windows PowerShell 5.1 按 ANSI 代码页读
# 无 BOM 的脚本，中文字符串会被读坏
find_program(MYDOCK_PWSH_EXE NAMES pwsh pwsh.exe
    DOC "PowerShell 7（pwsh），用于构建时生成应用图标")
if(NOT MYDOCK_PWSH_EXE)
    message(FATAL_ERROR
        "找不到 PowerShell 7（pwsh）：构建时要用它运行 scripts/make-app-icon.ps1 生成应用图标。\n"
        "安装：winget install --id Microsoft.PowerShell，或用 -DMYDOCK_PWSH_EXE=<pwsh.exe 路径> 指定。")
endif()

set(MYDOCK_APP_ICON_SOURCE "${CMAKE_SOURCE_DIR}/assets/icons/app/app-launcher.png")
set(MYDOCK_APP_ICON "${CMAKE_BINARY_DIR}/generated/my_dock/app.ico"
    CACHE INTERNAL "构建时生成的多尺寸应用图标（exe 资源与 MSI 产品图标共用）")
set(_mydock_icon_script "${CMAKE_SOURCE_DIR}/scripts/make-app-icon.ps1")

# 默认执行策略可能是 Restricted：-ExecutionPolicy Bypass 只对这一次调用生效
add_custom_command(
    OUTPUT "${MYDOCK_APP_ICON}"
    COMMAND "${MYDOCK_PWSH_EXE}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
            -File "${_mydock_icon_script}"
            -SourcePng "${MYDOCK_APP_ICON_SOURCE}"
            -DestinationIco "${MYDOCK_APP_ICON}"
    DEPENDS "${MYDOCK_APP_ICON_SOURCE}" "${_mydock_icon_script}"
    COMMENT "生成多尺寸应用图标 app.ico（16/24/32/48/64/256）"
    VERBATIM
)
add_custom_target(my_dock_app_icon DEPENDS "${MYDOCK_APP_ICON}")

# 给一个可执行目标嵌入应用图标与版本信息：生成对应的 .rc、挂到目标上，并让 .res 跟着 ICO 重编。
#
#   TARGET       要嵌入资源的可执行目标（my_dock / my_dock_widgets / my_dock_wallpaper）
#   DESCRIPTION  文件属性「文件说明」里的文本
#
# 副作用：生成 ${CMAKE_BINARY_DIR}/generated/my_dock/<TARGET>.rc（版本信息里的原始文件名 /
# 内部名取目标的 OUTPUT_NAME）并加入目标的源文件；给该 .rc 声明 ICO 的 OBJECT_DEPENDS
# （rc 不跟踪 ICON 引用的文件）；让目标依赖 my_dock_app_icon，保证构建产物里先有 app.ico。
function(mydock_add_app_resources)
    cmake_parse_arguments(ARG "" "TARGET;DESCRIPTION" "" ${ARGN})
    if(NOT ARG_TARGET)
        message(FATAL_ERROR "mydock_add_app_resources: 缺少 TARGET")
    endif()

    get_target_property(_output_name ${ARG_TARGET} OUTPUT_NAME)
    if(NOT _output_name)
        set(_output_name "${ARG_TARGET}")
    endif()

    # configure_file 的变量：rc 字符串里用正斜杠，避免反斜杠被当成转义
    set(MYDOCK_RC_ICON_PATH "${MYDOCK_APP_ICON}")
    set(MYDOCK_RC_DESCRIPTION "${ARG_DESCRIPTION}")
    set(MYDOCK_RC_ORIGINAL_FILENAME "${_output_name}.exe")
    set(MYDOCK_RC_INTERNAL_NAME "${_output_name}")
    set(_rc "${CMAKE_BINARY_DIR}/generated/my_dock/${ARG_TARGET}.rc")
    configure_file("${CMAKE_SOURCE_DIR}/cmake/AppResource.rc.in" "${_rc}" @ONLY)

    target_sources(${ARG_TARGET} PRIVATE "${_rc}")
    # rc 编译器的头文件依赖扫描不跟踪 ICON 引用的文件：显式声明，图标重新生成后 .res 跟着重编
    set_source_files_properties("${_rc}" PROPERTIES OBJECT_DEPENDS "${MYDOCK_APP_ICON}")
    add_dependencies(${ARG_TARGET} my_dock_app_icon)
endfunction()
