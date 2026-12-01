# 把与当前构建配置匹配的 Qt 插件目录复制到可执行文件旁边，并补齐插件自己的依赖 DLL。
#
# 为什么需要：vcpkg 的 applocal 部署只复制 Qt DLL，不复制 plugins/；
# 缺少 platforms/qwindows(d).dll 时进程会在启动阶段 abort，并弹出
# 「Microsoft Visual C++ Runtime Library」对话框。
# Debug 与 Release 的插件文件名带不带 d 后缀不同，必须按 Qt6Core(d).dll 的实际位置定位。
#
# 为什么还要解析插件依赖：applocal 只覆盖可执行文件的直接依赖，插件 DLL 的依赖
# 不会被带进产物目录。例如 imageformats/qjpeg(d).dll 依赖 jpeg62.dll，
# 缺失时 QImageReader 解码系统壁纸 JPEG 静默失败（启动台壁纸退化成深色渐变）。
# 这里用 GET_RUNTIME_DEPENDENCIES 递归解析刚复制过去的插件，只把「解析结果位于
# Qt bin 目录下」的 DLL 复制过去：系统目录（kernel32、user32 等）与 VC 运行库
# 一律跳过，绝不整目录拷贝 C:\Windows\System32。
#
# 为什么还要 tls：小部件宿主的天气模块走 HTTPS，Qt Network 的 TLS 后端是插件形态
# （tls/qschannelbackend.dll，vcpkg 的 qtbase 带 network 特性时才有）。缺它时请求会以
# 「TLS initialization failed」失败，天气界面上只看到 cloud-question，构建却依然成功。
#
# 调用方式（由 CMakeLists.txt 的 POST_BUILD 触发）：
#   cmake -DQT_CORE_DLL=<Qt6Core(d).dll 路径> -DTARGET_DIR=<exe 目录> -P DeployQtPlugins.cmake

if(NOT DEFINED QT_CORE_DLL OR NOT DEFINED TARGET_DIR)
    message(FATAL_ERROR "DeployQtPlugins.cmake: QT_CORE_DLL 与 TARGET_DIR 必须同时提供")
endif()

get_filename_component(_qt_bin_dir "${QT_CORE_DLL}" DIRECTORY)
get_filename_component(_qt_prefix_dir "${_qt_bin_dir}" DIRECTORY)
set(_qt_plugin_root "${_qt_prefix_dir}/Qt6/plugins")

if(NOT IS_DIRECTORY "${_qt_plugin_root}")
    message(WARNING "未找到 Qt 插件目录，跳过部署：${_qt_plugin_root}")
    return()
endif()

# 已部署的插件目录（相对 TARGET_DIR），后面按这份清单解析依赖
set(_deployed_plugin_dirs "")

# 并发保护：my_dock、my_dock_widgets 与 my_dock_wallpaper 共用同一个产物目录，多个 POST_BUILD
# 可能同时进来。
# file(COPY) 会重设目标文件权限，双方同时写 imageformats/*.dll 会报
# 「cannot set permissions … Permission denied」。用文件锁串行化；锁随本进程退出释放
# （GUARD PROCESS），所以脚本中途 return 也不会留下死锁。根 CMakeLists.txt 另有
# add_dependencies 把三个目标的构建顺序固定下来（dock → 宿主 → 壁纸辅助进程），
# 这里是给「以后再加一个部署目标」用的兜底。
file(LOCK "${TARGET_DIR}/.qt-plugins-deploy.lock"
    GUARD PROCESS
    TIMEOUT 120
    RESULT_VARIABLE _deploy_lock_result)
if(NOT _deploy_lock_result STREQUAL "0")
    message(WARNING "无法获取 Qt 插件部署锁（${_deploy_lock_result}）：继续执行可能与其他目标并发写同一目录")
endif()

foreach(_plugin_dir platforms styles imageformats iconengines tls)
    if(IS_DIRECTORY "${_qt_plugin_root}/${_plugin_dir}")
        file(COPY "${_qt_plugin_root}/${_plugin_dir}" DESTINATION "${TARGET_DIR}")
        # 插件目录里的 .pdb 是 Qt 自己的调试符号，体积大且与运行无关，部署时清掉
        file(GLOB _plugin_pdbs "${TARGET_DIR}/${_plugin_dir}/*.pdb")
        if(_plugin_pdbs)
            file(REMOVE ${_plugin_pdbs})
        endif()
        message(STATUS "部署 Qt 插件目录：${_plugin_dir}")
        list(APPEND _deployed_plugin_dirs "${_plugin_dir}")
    endif()
endforeach()

if(NOT _deployed_plugin_dirs)
    return()
endif()

# ---- 插件依赖 DLL ----
# 递归解析（DEPENDENCIES 变量默认就是递归的传递闭包），搜索路径只给 Qt bin 目录；
# 解析不到的一律留在 UNRESOLVED 里，不报错——系统 DLL 由 OS 提供，本来就不该部署。
set(_plugin_dlls "")
foreach(_plugin_dir IN LISTS _deployed_plugin_dirs)
    file(GLOB _dir_dlls "${TARGET_DIR}/${_plugin_dir}/*.dll")
    list(APPEND _plugin_dlls ${_dir_dlls})
endforeach()

if(_plugin_dlls)
    # CMP0207（CMake 4.1+）：分辨率匹配前先规范化路径，避免反斜杠/正斜杠混用导致漏判
    if(POLICY CMP0207)
        cmake_policy(SET CMP0207 NEW)
    endif()

    file(GET_RUNTIME_DEPENDENCIES
        LIBRARIES ${_plugin_dlls}
        DIRECTORIES "${_qt_bin_dir}"
        RESOLVED_DEPENDENCIES_VAR _plugin_deps
        UNRESOLVED_DEPENDENCIES_VAR _plugin_deps_unresolved
    )

    # 统一小写后比较前缀：Windows 路径不区分大小写，dumpbin 给出的盘符大小写不一定与
    # CMake 的 $<TARGET_FILE:Qt6::Core> 一致
    string(TOLOWER "${_qt_bin_dir}" _qt_bin_dir_lower)
    set(_deployed_deps "")
    foreach(_dep IN LISTS _plugin_deps)
        # 扩展名同样先转小写再比较：少数工具链会产出 .DLL 后缀，区分大小写会漏部署
        get_filename_component(_dep_ext "${_dep}" EXT)
        string(TOLOWER "${_dep_ext}" _dep_ext_lower)
        if(NOT _dep_ext_lower STREQUAL ".dll")
            continue()
        endif()

        get_filename_component(_dep_dir "${_dep}" DIRECTORY)
        string(TOLOWER "${_dep_dir}" _dep_dir_lower)
        # 方向说明：cmake_path(IS_PREFIX <path-var> <input> <out>) 判断的是
        # 「<input> 是否以 <path-var> 为前缀」，即 <path-var> 必须是父目录。
        # 这里第一个参数是 Qt bin 目录，第二个是被测的依赖目录；写反会把所有依赖
        # 都判成「不在 Qt bin 目录下」，jpeg62.dll 就会静默漏部署。
        cmake_path(IS_PREFIX _qt_bin_dir_lower "${_dep_dir_lower}" NORMALIZE _dep_in_qt_bin)
        if(NOT _dep_in_qt_bin)
            # 系统目录 / VC 运行库：由操作系统提供，禁止复制进产物目录
            continue()
        endif()

        # 不按「目标已存在」跳过：vcpkg / Qt 升级后旧的 jpeg62.dll 必须能被刷新，
        # 否则会留下 ABI 不匹配的旧 DLL。file(COPY) 自己会比较时间戳，未变化时不动
        get_filename_component(_dep_name "${_dep}" NAME)
        file(COPY "${_dep}" DESTINATION "${TARGET_DIR}")
        list(APPEND _deployed_deps "${_dep_name}")
    endforeach()

    if(_deployed_deps)
        list(JOIN _deployed_deps ", " _deployed_deps_text)
        message(STATUS "部署插件依赖 DLL：${_deployed_deps_text}")
    endif()

    # 解析不到的依赖不算失败（系统 DLL 由 OS 提供），但要可见：
    # 插件真依赖某个缺失的 DLL 时，这里是唯一的线索。
    # 三步过滤，否则真正缺的名字会被系统 DLL 挤到省略号里：
    # 1. 去重（同名会按插件个数重复出现）；
    # 2. 滤掉 api-ms-win-* / ext-ms-* 这类由系统按名字解析的 API 集；
    # 3. 滤掉 %SystemRoot%\System32 下已经存在的名字——它们运行时由 OS 提供，
    #    不是「缺失」。
    # 剩下的才计数、排序，并且只列前 8 个，避免把构建日志刷爆。
    if(_plugin_deps_unresolved)
        set(_unresolved_seen "")
        set(_meaningful_unresolved "")
        foreach(_unresolved_name IN LISTS _plugin_deps_unresolved)
            string(TOLOWER "${_unresolved_name}" _unresolved_name_lower)
            if(_unresolved_name_lower MATCHES "^(api-ms-win|ext-ms)-")
                continue()
            endif()
            if(_unresolved_name_lower IN_LIST _unresolved_seen)
                continue()
            endif()
            list(APPEND _unresolved_seen "${_unresolved_name_lower}")
            if(EXISTS "$ENV{SystemRoot}/System32/${_unresolved_name}")
                continue()
            endif()
            list(APPEND _meaningful_unresolved "${_unresolved_name}")
        endforeach()
        if(_meaningful_unresolved)
            list(SORT _meaningful_unresolved)
            list(LENGTH _meaningful_unresolved _unresolved_count)
            list(SUBLIST _meaningful_unresolved 0 8 _unresolved_sample)
            list(JOIN _unresolved_sample ", " _unresolved_text)
            if(_unresolved_count GREATER 8)
                string(APPEND _unresolved_text ", ...")
            endif()
            message(STATUS "插件依赖未解析（${_unresolved_count} 个，可能缺失）：${_unresolved_text}")
        endif()
    endif()
endif()
