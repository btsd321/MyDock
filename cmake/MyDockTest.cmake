# my_dock 测试目标公共函数。
#
# 一次调用生成一个测试目标（可执行文件、include 目录、MYDOCK_TESTING、链接与 ctest 注册）：
#
#   mydock_add_test(
#       NAME        skinloader                       # 目标与 ctest 名 = tst_<NAME>
#       SOURCES     SkinLoader_test.cpp               # 测试源（相对当前目录）
#       LIBS        my_dock_render                    # 链接的模块库（首选）
#       MODULE_SRC  ${CMAKE_SOURCE_DIR}/src/render/SkinJson.cpp ...   # 需要替换实现时才列
#       INCLUDES    ${CMAKE_SOURCE_DIR}/tests/support # 额外 include 目录（可选）
#       LABELS      widget                            # unit / widget / desktop
#       TESTLIB     OFF                               # 已链模块库时关掉 my_dock_testlib（默认 ON）
#       ENVIRONMENT "MYDOCK_GUI_TESTS=1"              # 额外环境变量（可选）
#   )
#
# 约定：
# - 可执行名与 add_test 名固定 `tst_<NAME>`（`ctest -R tst_` 可筛全部用例）；
# - include 目录、MYDOCK_TESTING 门控、my_dock_testlib（默认，可用 TESTLIB OFF 关掉）+ Qt6::Test 由函数统一加；
# - `LABELS widget` 时自动给测试设 `QT_QPA_PLATFORM=minimal`（本仓库的 Qt 未部署 offscreen 插件）：
#   真 QWidget 逻辑（构造、信号、几何）不需要显示器即可跑，沙盒只留给 desktop 层；
# - `LABELS` 同时写进 ctest 的 LABELS 属性，于是可以 `ctest -L unit` / `ctest -L widget`。
#
# 分层约定：
#   unit    —— QTEST_GUILESS_MAIN，纯逻辑，毫秒级
#   widget  —— QTEST_MAIN + minimal 平台，真 QWidget 但不依赖显示器
#   desktop —— 真实桌面行为（AppBar 工作区、全局热键、真实拖拽），只能进沙盒

include_guard(GLOBAL)

function(mydock_add_test)
    cmake_parse_arguments(
        ARG                                                      # 前缀
        ""                                                       # 布尔参数
        "NAME;TESTLIB;APP_ASSETS"                                # 单值参数
        "SOURCES;MODULE_SRC;LIBS;INCLUDES;LABELS;ENVIRONMENT;DATA;DATA_AS"   # 多值参数
        ${ARGN}
    )
    if(NOT ARG_NAME)
        message(FATAL_ERROR "mydock_add_test: 缺少 NAME")
    endif()
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "mydock_add_test(${ARG_NAME}): 缺少 SOURCES")
    endif()

    # 目标与 ctest 名统一为 tst_<name>（Qt Creator / Qt 官方一致：ctest -R tst_ 可筛全部用例）
    set(_target "tst_${ARG_NAME}")

    qt_add_executable(${_target}
        ${ARG_SOURCES}
        ${ARG_MODULE_SRC}
    )

    target_include_directories(${_target} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/generated
        ${ARG_INCLUDES}
    )

    # my_dock_testlib 与模块库都编译 core/dock/launcher 源码，同时链接会让同一份实现出现两次
    # （静态库顺序决定谁被抽取，属于隐性 ODR 风险）。因此由调用方显式声明：
    # 还没迁到模块库的用例保持默认（TESTLIB ON），迁好的写 TESTLIB OFF。
    set(_testlib ON)
    if(DEFINED ARG_TESTLIB AND NOT ARG_TESTLIB)
        set(_testlib OFF)
    endif()
    if(_testlib)
        target_link_libraries(${_target} PRIVATE my_dock_testlib)
    endif()

    target_link_libraries(${_target} PRIVATE
        ${ARG_LIBS}
        Qt6::Test
    )

    target_compile_definitions(${_target} PRIVATE MYDOCK_TESTING)

    # 与主程序共用素材清单（根 CMakeLists 里的 MYDOCK_APP_ASSETS）：内置图标库、菜单图标
    # 这类用例要能枚举 :/icons/**，缺了资源只会静默拿到空图标。APP_ASSETS ON 即整棵挂上。
    if(ARG_APP_ASSETS)
        set(_app_assets "")
        foreach(_asset IN LISTS MYDOCK_APP_ASSETS)
            list(APPEND _app_assets "${CMAKE_SOURCE_DIR}/${_asset}")
        endforeach()
        qt_add_resources(${_target} "${ARG_NAME}_app_assets"
            PREFIX "/"
            BASE "${CMAKE_SOURCE_DIR}/assets"
            FILES ${_app_assets}
        )
    endif()

    # 测试数据（图片、JSON 样本…）挂到 :/ 根下，对齐 Qt 官方「测试数据自动成资源」的做法。
    # 同一份资源名在不同目标里互不影响（资源是按目标编译的）。
    if(ARG_DATA)
        # 只有绝对路径必须给别名（rcc 无法从绝对路径推出 :/ 下的位置）；
        # 相对路径保持原样，否则 `data/foo.json` 会被压成 `:/foo.json`，
        # 不同子目录的同名文件还会撞到同一个别名上。
        foreach(_data_file IN LISTS ARG_DATA)
            if(IS_ABSOLUTE "${_data_file}")
                get_filename_component(_data_name "${_data_file}" NAME)
                set_source_files_properties("${_data_file}" PROPERTIES QT_RESOURCE_ALIAS "${_data_name}")
            endif()
        endforeach()
        qt_add_resources(${_target} "${ARG_NAME}_testdata"
            PREFIX "/"
            FILES ${ARG_DATA}
        )
    endif()

    # 需要保留目录结构的样本（主程序里是 :/icons/ui/cpu.svg 这类路径）：
    # DATA_AS 按「文件, 别名」成对给出，别名是相对 :/ 的完整路径。
    # 注意：QT_RESOURCE_ALIAS 是**目录级**属性，同一目录下所有目标的同名文件共享它；
    # 因此同一份文件不要在不同用例里给出不同别名（会互相覆盖）。
    if(ARG_DATA_AS)
        set(_data_as ${ARG_DATA_AS})
        list(LENGTH _data_as _data_as_len)
        # 文件/别名必须成对：奇数项会让尾部静默丢失，等 rcc 或运行期才发现，代价太高
        math(EXPR _data_as_remainder "${_data_as_len} % 2")
        if(NOT _data_as_remainder EQUAL 0)
            message(FATAL_ERROR
                "mydock_add_test(${ARG_NAME}): DATA_AS 需要「文件, 别名」成对出现，当前给了 ${_data_as_len} 项")
        endif()
        math(EXPR _data_as_pairs "${_data_as_len} / 2 - 1")
        set(_data_as_files "")
        foreach(_i RANGE ${_data_as_pairs})
            math(EXPR _file_index "${_i} * 2")
            math(EXPR _alias_index "${_file_index} + 1")
            list(GET _data_as ${_file_index} _file)
            list(GET _data_as ${_alias_index} _alias)
            set_source_files_properties("${_file}" PROPERTIES QT_RESOURCE_ALIAS "${_alias}")
            list(APPEND _data_as_files "${_file}")
        endforeach()
        qt_add_resources(${_target} "${ARG_NAME}_testdata_as"
            PREFIX "/"
            FILES ${_data_as_files}
        )
    endif()

    add_test(NAME tst_${ARG_NAME} COMMAND ${_target})

    if(ARG_LABELS)
        set_tests_properties(tst_${ARG_NAME} PROPERTIES LABELS "${ARG_LABELS}")
    endif()

    # widget 层统一无头：用例仍是真 QWidget，只是不需要显示器。
    # 用 minimal 而不是 offscreen：本仓库的 Qt（vcpkg）只部署了 windows/direct2d/minimal
    # 三个平台插件，offscreen 插件不存在，写 offscreen 会直接起不来。
    # 插件目录要显式指定，否则测试 exe 在 build 目录下找不到 platforms/。
    set(_env ${ARG_ENVIRONMENT})
    list(FIND ARG_LABELS "widget" _widget_index)
    if(NOT _widget_index EQUAL -1)
        list(APPEND _env "QT_QPA_PLATFORM=minimal")
        # 插件根目录就是构建输出目录（windeployqt 把 platforms/ 放在这里）
        list(APPEND _env "QT_PLUGIN_PATH=${CMAKE_BINARY_DIR}")
    endif()
    if(_env)
        set_tests_properties(tst_${ARG_NAME} PROPERTIES ENVIRONMENT "${_env}")
    endif()
endfunction()

# 按目录批量注册：把当前目录下的 tst_*.cpp 全部注册成独立用例。
#
# 用于 tests/auto/<模块>/<层>/ 这种「目录即语义」的布局：
#   tests/auto/core/unit/CMakeLists.txt
#     mydock_add_tests_in_dir(LIBS my_dock_core LABELS unit)
#
# 新增用例 = 往该目录放一个 tst_<名字>.cpp，不用改任何 CMake（GLOB CONFIGURE_DEPENDS）。
function(mydock_add_tests_in_dir)
    cmake_parse_arguments(ARG "" "" "LIBS;LABELS;INCLUDES;MODULE_SRC;DATA" ${ARGN})

    file(GLOB _mydock_test_sources CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/tst_*.cpp)

    foreach(_mydock_test_source IN LISTS _mydock_test_sources)
        get_filename_component(_mydock_test_stem "${_mydock_test_source}" NAME_WE)
        string(REGEX REPLACE "^tst_" "" _mydock_test_name "${_mydock_test_stem}")
        mydock_add_test(
            NAME       ${_mydock_test_name}
            SOURCES    ${_mydock_test_source}
            LIBS       ${ARG_LIBS}
            LABELS     ${ARG_LABELS}
            INCLUDES   ${ARG_INCLUDES}
            MODULE_SRC ${ARG_MODULE_SRC}
            DATA       ${ARG_DATA}
        )
    endforeach()
endfunction()
# 挂载模块目录下的「层」子目录（unit / widget / desktop）。
#
# 模块目录的 CMakeLists.txt 只需一行：
#   mydock_add_test_layers()
function(mydock_add_test_layers)
    file(GLOB _mydock_test_layers CONFIGURE_DEPENDS
        LIST_DIRECTORIES true ${CMAKE_CURRENT_SOURCE_DIR}/*)

    foreach(_mydock_test_layer IN LISTS _mydock_test_layers)
        if(IS_DIRECTORY "${_mydock_test_layer}" AND
           EXISTS "${_mydock_test_layer}/CMakeLists.txt")
            add_subdirectory("${_mydock_test_layer}")
        endif()
    endforeach()
endfunction()