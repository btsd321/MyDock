# @file   MsvcShowIncludes.cmake
# @brief  修正本地化 MSVC 下 Ninja 的 /showIncludes 依赖前缀。
#
# @details
# 中文版 cl 输出的依赖行形如「注意: 包含文件:  C:\...」，编码为 UTF-8。
# CMake 自带的探测按系统代码页（cp936）解码这段输出，得到乱码前缀写进 rules.ninja，
# Ninja 因此认不出任何依赖行，所有 .obj 记录为 #deps 0：修改头文件不会触发重编，
# 旧 .obj 会按过时的类布局访问对象，表现为 0xC0000409 / 0xC0000374 / 链接到旧签名。
#
# 这里用 ENCODING UTF8 重新探测一次前缀并覆盖 CMAKE_CL_SHOWINCLUDES_PREFIX。
# 只在 Ninja + MSVC 下生效；英文版编译器探测结果与 CMake 一致，覆盖无副作用。
#
# @note 必须在 project() 之后 include，此时 CMAKE_CXX_COMPILER 已确定。

if(NOT MSVC OR NOT CMAKE_GENERATOR MATCHES "Ninja")
    return()
endif()

set(_mydock_probe_dir "${CMAKE_BINARY_DIR}/CMakeFiles/showincludes-probe")
file(MAKE_DIRECTORY "${_mydock_probe_dir}")
file(WRITE "${_mydock_probe_dir}/probe_header.h" "#pragma once\n")
file(WRITE "${_mydock_probe_dir}/probe.cpp" "#include \"probe_header.h\"\n")

execute_process(
    COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /c probe.cpp /Foprobe.obj
    WORKING_DIRECTORY "${_mydock_probe_dir}"
    OUTPUT_VARIABLE _mydock_probe_out
    ERROR_VARIABLE _mydock_probe_err
    RESULT_VARIABLE _mydock_probe_rc
    ENCODING UTF8)

# 依赖行格式：<前缀><若干空格><绝对路径>probe_header.h；取路径前的非空白前缀
string(REGEX MATCH "([^\r\n]*[^ \r\n])[ ]+[A-Za-z]:[^\r\n]*probe_header\\.h"
       _mydock_probe_line "${_mydock_probe_out}")

if(_mydock_probe_rc EQUAL 0 AND CMAKE_MATCH_1)
    # 只接受无损 UTF-8 解码：出现 U+FFFD（字节 EF BF BD）说明 cl 输出的是本地代码页（如 cp936），
    # 这种机器上 CMake 默认探测本来就是对的，不能覆盖
    set(_mydock_probe_prefix "${CMAKE_MATCH_1}")
    file(WRITE "${_mydock_probe_dir}/prefix_check" "${_mydock_probe_prefix}")
    file(READ "${_mydock_probe_dir}/prefix_check" _mydock_prefix_hex HEX)
    if(NOT _mydock_prefix_hex MATCHES "efbfbd")
        set(CMAKE_CL_SHOWINCLUDES_PREFIX "${_mydock_probe_prefix} ")
        message(STATUS "MSVC /showIncludes prefix: '${CMAKE_CL_SHOWINCLUDES_PREFIX}'")
    else()
        message(STATUS "cl /showIncludes 输出不是 UTF-8，保留 CMake 默认探测的前缀")
    endif()
else()
    message(WARNING "无法探测 MSVC /showIncludes 前缀（rc=${_mydock_probe_rc}，"
                    "stderr=${_mydock_probe_err}），头文件依赖可能失效，改动头文件后请执行 clean 重建")
endif()

unset(_mydock_probe_dir)
unset(_mydock_probe_out)
unset(_mydock_probe_err)
unset(_mydock_probe_rc)
unset(_mydock_probe_line)
unset(_mydock_probe_prefix)
unset(_mydock_prefix_hex)
