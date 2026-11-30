/**
 * @file   Lz4Block.hpp
 * @brief  LZ4 块解压（PKG 条目链与 TEXB mipmap 内的压缩数据）。
 *
 * @details 包装 `LZ4_decompress_safe`：解压后大小必须由调用方从文件头给出，并受
 *          `kMaxLz4BlockBytes` 限制；实际解出的字节数与声明不一致即判定失败。
 *
 * @note lz4 头文件只出现在 Lz4Block.cpp 里。
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <optional>

namespace my_dock::wallpaper::format
{
/**
 * @brief 解压一个 LZ4 块。
 * @param compressed 压缩数据。
 * @param decompressedSize 文件头声明的解压后字节数。
 * @param error 失败原因，可为 nullptr。
 * @return 解压结果；声明大小非法、超过上限、数据损坏或解出长度不符时返回 `nullopt`。
 */
std::optional<QByteArray> decompressLz4Block(const QByteArray& compressed, qint64 decompressedSize,
                                             QString* error);
}  // namespace my_dock::wallpaper::format
