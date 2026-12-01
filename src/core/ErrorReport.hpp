/**
 * @file   ErrorReport.hpp
 * @brief  统一的「可选出参错误描述」写入函数。
 *
 * @details
 * 约定：需要汇报错误的接口都把原因写进可选的 `QString* error`，调用方不关心时传
 * nullptr。本函数是这条约定的唯一实现：写文本、不做格式化、不写日志。
 *
 * 用法：在实现文件的外层命名空间里加 `using my_dock::core::setError;`，调用点即可
 * 继续保持无限定的 `setError(error, ...)` 写法；`core` 自己的实现直接可见，无需 using。
 */
#pragma once

#include <QString>

namespace my_dock::core
{
/**
 * @brief 写入错误描述（调用方未请求错误文本时静默忽略）。
 * @param error 可选的错误输出参数。
 * @param message 错误描述；传空串表示清空上一次的错误。
 */
inline void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}
}  // namespace my_dock::core
