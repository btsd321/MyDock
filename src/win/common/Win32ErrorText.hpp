/**
 * @file   Win32ErrorText.hpp
 * @brief  Win32 错误码与 HRESULT 的可读文本。
 *
 * @details
 * - `systemErrorText()`：`FormatMessageW` 取系统错误文本，拼成 `文本（错误码 N）`，
 *   系统没有对应文本时只给 `错误码 N`；
 * - `hresultHex()`：把 HRESULT 格式化成 8 位小写十六进制 `0x80004005`。
 *
 * @note 头文件只用 Qt 类型：错误码以 `quint32` / `qint32` 传入，使用方不必 include `windows.h`。
 */

#pragma once

#include <QString>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief 把 Win32 错误码转成可读的中文提示。
 * @param code Win32 错误码（`GetLastError()` 或注册表 API 的 `LSTATUS`）。
 * @return `系统错误文本（错误码 N）`；系统没有对应文本时为 `错误码 N`。
 */
QString systemErrorText(quint32 code);

/**
 * @brief 把 HRESULT 格式化成十六进制文本。
 * @param result HRESULT 原值。
 * @return 形如 `0x80004005` 的文本（8 位、小写、不足补 0）。
 */
QString hresultHex(qint32 result);
}  // namespace my_dock::win
