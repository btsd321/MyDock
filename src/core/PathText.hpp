/**
 * @file   PathText.hpp
 * @brief  把路径文本统一成 Windows 原生分隔符。
 *
 * @details
 * `QDir` 拼出来的路径一律是正斜杠，直接拼进提示、日志或注册表值会出现「半 `\`
 * 半 `/`」。这里收口「按 Windows 习惯写路径」这一件事，展示给用户、写进配置文件、
 * 传给 Win32 API 的路径都该过它。
 *
 * 边界：本函数只替换分隔符，**不做比较用的键归一化**（大小写折叠、`//?/` 前缀剥离、
 * `cleanPath` 等）。需要「两个路径是不是同一个」时用 `core/RunningMatch` 之类的
 * 键函数，不要把两种语义混进一个 helper。
 */
#pragma once

#include <QDir>
#include <QString>

namespace my_dock::core
{
/**
 * @brief 把路径写成 Windows 原生形式。
 * @param path 任意分隔符风格的路径；空串原样返回空串。
 * @return 反斜杠分隔的路径。
 * @note 只做分隔符替换：不解析、不化简、不判断存在性。
 * @warning 会改写所有 `/`，因此只适用于文件系统路径；URI（`https://…`、`ms-settings:`）
 *          与 `shell:` 目标不能过这个函数。
 */
inline QString toUserPath(const QString& path)
{
    return path.isEmpty() ? QString() : QDir::toNativeSeparators(path);
}
}  // namespace my_dock::core
