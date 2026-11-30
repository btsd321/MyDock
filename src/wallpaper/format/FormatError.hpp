/**
 * @file   FormatError.hpp
 * @brief  解析层内部共用的错误文案写入函数。
 *
 * @details 各解析函数都用 `QString* error` 回报失败原因，调用方可以传 nullptr；
 *          这里统一「可空指针写入」的写法，避免每个 .cpp 各写一份。
 *
 * @note 仅供 `wallpaper/format` 目录内部使用，不属于对外契约。
 */
#pragma once

#include <QString>

namespace my_dock::wallpaper::format::detail
{
/**
 * @brief 写入失败原因。
 * @param error 输出指针，可为 nullptr（此时什么也不做）。
 * @param message 失败原因文案。
 */
inline void setFormatError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}
}  // namespace my_dock::wallpaper::format::detail
