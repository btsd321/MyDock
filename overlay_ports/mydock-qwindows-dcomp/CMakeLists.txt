# my_dock 的 Windows 平台插件（fork 自 qtbase v6.11.2 的 src/plugins/platforms/windows）
#
# 由 vcpkg overlay port 调用：源码包来自 fork 的 my_dock 分支（只含插件源码与许可文本），
# 这里把它编成 qwindowsdcomp.dll，安装到 Qt 插件目录的 platforms/ 下，与 Qt 自带的
# qwindows.dll 并存（插件元数据的 key 是 windowsdcomp，用 -platform windowsdcomp 选择）。
#
# 上游的构建描述（同目录的 CMakeLists.txt 原件）不会被使用：它依赖 Qt 自己的构建系统。
# 上游按特性条件编译的 qwindowsglcontext / qwindowsvulkaninstance / qwindowssessionmanager
# 不纳入：它们依赖 vcpkg 版 Qt 未安装的私有头，且对应 QT_CONFIG 在该构建里是关闭的。

cmake_minimum_required(VERSION 3.21)
project(qwindowsdcomp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui OpenGL)

set(CMAKE_AUTOMOC ON)

set(_qwindows_src_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/platforms/windows")

set(_qwindows_sources
    main.cpp
    qwin10helpers.cpp
    qwindowsapplication.cpp
    qwindowsbackingstore.cpp
    qwindowscontext.cpp
    qwindowscursor.cpp
    qwindowsdialoghelpers.cpp
    qwindowsdropdataobject.cpp
    qwindowsgdiintegration.cpp
    qwindowsgdinativeinterface.cpp
    qwindowsiconengine.cpp
    qwindowsinputcontext.cpp
    qwindowsintegration.cpp
    qwindowsinternalmimedata.cpp
    qwindowskeymapper.cpp
    qwindowsmenu.cpp
    qwindowsmimeregistry.cpp
    qwindowsnativeinterface.cpp
    qwindowsole.cpp
    qwindowsopengltester.cpp
    qwindowspointerhandler.cpp
    qwindowsscreen.cpp
    qwindowsservices.cpp
    qwindowstheme.cpp
    qwindowswindow.cpp
    qwindowswindowclassdescription.cpp
    qwindowswindowclassregistry.cpp
    # 上游用 qt_internal_extend_target 按特性追加的源
    qwindowsclipboard.cpp
    qwindowsdrag.cpp
    qwindowstabletsupport.cpp
    qwindowssystemtrayicon.cpp
    qwindowsdcomp.cpp
    qwindowssessionmanager.cpp
    qwindowsglcontext.cpp
)

# 绝对路径的源（uiautomation/*）与上面的相对路径混在一起处理
file(GLOB _qwindows_uia_sources "${_qwindows_src_dir}/uiautomation/*.cpp")
set(_qwindows_all)
foreach(_file IN LISTS _qwindows_sources _qwindows_uia_sources)
    if(NOT IS_ABSOLUTE "${_file}")
        list(APPEND _qwindows_all "${_qwindows_src_dir}/${_file}")
    else()
        list(APPEND _qwindows_all "${_file}")
    endif()
endforeach()

add_library(qwindowsdcomp MODULE ${_qwindows_all} "${_qwindows_src_dir}/windows.json")

# Qt 的私有头按版本目录安装，需要拼出 <includes>/QtGui/<ver> 这样的根，才能对上源码里的
# <QtGui/private/...> 与 <qpa/...> 两种写法
get_target_property(_qt_include_dirs Qt6::Gui INTERFACE_INCLUDE_DIRECTORIES)
foreach(_dir IN LISTS _qt_include_dirs)
    if(_dir MATCHES "/include/Qt6$")
        set(_qt_include_root "${_dir}")
    endif()
endforeach()
if(NOT _qt_include_root)
    message(FATAL_ERROR "无法从 Qt6::Gui 推导 Qt 头目录（期望形如 .../include/Qt6）")
endif()
get_target_property(_qt_version Qt6::Core VERSION)
if(NOT _qt_version)
    set(_qt_version "6.11.2")
endif()
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" _qt_version "${_qt_version}")

target_include_directories(
    qwindowsdcomp
    PRIVATE "${_qwindows_src_dir}"
            "${_qt_include_root}/QtCore/${_qt_version}"
            "${_qt_include_root}/QtCore/${_qt_version}/QtCore"
            "${_qt_include_root}/QtCore/${_qt_version}/QtCore/private"
            "${_qt_include_root}/QtGui/${_qt_version}"
            "${_qt_include_root}/QtGui/${_qt_version}/QtGui"
            "${_qt_include_root}/QtGui/${_qt_version}/QtGui/private"
            "${_qt_include_root}/QtGui/${_qt_version}/QtGui/qpa"
            # 平板支持用的 wintab.h 由 Qt 自带在 src/3rdparty/wintab
            "${CMAKE_CURRENT_SOURCE_DIR}/src/3rdparty/wintab"
)

target_compile_definitions(qwindowsdcomp PRIVATE QT_NO_CAST_FROM_ASCII QT_PLUGIN)
# fork 的 Qt 源码按 /W3 编译，不套用 my_dock 的「警告即错误」
if(MSVC)
    target_compile_options(qwindowsdcomp PRIVATE /WX-)
endif()

target_link_libraries(
    qwindowsdcomp
    PRIVATE Qt6::Core
            Qt6::Gui
            Qt6::OpenGL
            opengl32
            advapi32
            dwmapi
            gdi32
            uxtheme
            imm32
            ole32
            oleaut32
            setupapi
            shell32
            shlwapi
            user32
            winmm
            winspool
            wtsapi32
            shcore
            comdlg32
            d3d9
            runtimeobject
            uiautomationcore
            dcomp
            d3d11
            dxgi
)

# 资源：光标图片与 OpenGL 黑名单（上游用 qt_internal_add_resource 生成）
file(GLOB _qwindows_cursor_images "${_qwindows_src_dir}/images/*.png")
foreach(_image IN LISTS _qwindows_cursor_images)
    get_filename_component(_image_name "${_image}" NAME)
    set_source_files_properties("${_image}" PROPERTIES QT_RESOURCE_ALIAS "${_image_name}")
endforeach()
qt_add_resources(qwindowsdcomp "cursors"
    PREFIX "/qt-project.org/windows/cursors"
    FILES ${_qwindows_cursor_images}
)
qt_add_resources(qwindowsdcomp "openglblacklists"
    PREFIX "/qt-project.org/windows/openglblacklists"
    BASE "${_qwindows_src_dir}/openglblacklists"
    FILES "${_qwindows_src_dir}/openglblacklists/default.json"
)

set_target_properties(qwindowsdcomp PROPERTIES PREFIX "" OUTPUT_NAME "qwindowsdcomp")

# 与 qtbase 的插件布局一致：<prefix>/Qt6/plugins/platforms/<名字>.dll
# MODULE 目标在 Windows 上产出的是 RUNTIME 构件，但 CMake 仍要求给出 LIBRARY 目的地
install(TARGETS qwindowsdcomp
    RUNTIME DESTINATION "Qt6/plugins/platforms"
    LIBRARY DESTINATION "Qt6/plugins/platforms"
)
