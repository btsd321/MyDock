/**
 * @file   Lz4Block.cpp
 * @brief  LZ4 块解压实现：包装 `LZ4_decompress_safe`，并核对解出长度。
 *
 * @details
 * 解压后大小由文件头声明，先按 `kMaxLz4BlockBytes` 校验再分配输出缓冲，避免恶意文件
 * 用一个超大的声明值逼出巨额分配；`LZ4_decompress_safe` 保证不越界写，
 * 解出的字节数必须恰好等于声明值，否则视为损坏。
 *
 * @note lz4 头文件只出现在本文件里；调用方只见到 Qt 类型。
 */

#include <QByteArray>
#include <QString>
#include <QtGlobal>
#include <limits>

#include <lz4.h>

#include "wallpaper/format/FormatError.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/Lz4Block.hpp"

namespace my_dock::wallpaper::format
{
std::optional<QByteArray> decompressLz4Block(const QByteArray& compressed, qint64 decompressedSize,
                                             QString* error)
{
    using detail::setFormatError;

    if (decompressedSize < 0 || decompressedSize > kMaxLz4BlockBytes)
    {
        setFormatError(error, QStringLiteral("LZ4 解压后大小越界：%1").arg(decompressedSize));
        return std::nullopt;
    }
    // lz4 的接口用 32 位长度；压缩数据超过它没有合法场景
    constexpr qint64 kMaxLz4Int = std::numeric_limits<qint32>::max();
    if (compressed.size() > kMaxLz4Int)
    {
        setFormatError(error, QStringLiteral("LZ4 压缩数据过大：%1 字节").arg(compressed.size()));
        return std::nullopt;
    }

    // 空输出：合法的 LZ4 空块只有一个 0 令牌字节；也容忍零长度输入
    if (decompressedSize == 0)
    {
        const bool emptyBlock =
            compressed.isEmpty() || (compressed.size() == 1 && compressed.at(0) == '\0');
        if (!emptyBlock)
        {
            setFormatError(error, QStringLiteral("LZ4 声明解压大小为 0，但数据不是空块"));
            return std::nullopt;
        }
        return QByteArray();
    }
    if (compressed.isEmpty())
    {
        setFormatError(error, QStringLiteral("LZ4 压缩数据为空"));
        return std::nullopt;
    }

    QByteArray output(static_cast<qsizetype>(decompressedSize), Qt::Uninitialized);
    if (output.size() != static_cast<qsizetype>(decompressedSize))
    {
        setFormatError(error,
                       QStringLiteral("LZ4 输出缓冲分配失败：%1 字节").arg(decompressedSize));
        return std::nullopt;
    }

    // C 接口边界：lz4 以 32 位有符号整数传长度，上面已校验两者都在范围内
    const qint32 produced = LZ4_decompress_safe(compressed.constData(), output.data(),
                                                static_cast<qint32>(compressed.size()),
                                                static_cast<qint32>(decompressedSize));
    if (produced < 0)
    {
        setFormatError(error, QStringLiteral("LZ4 数据损坏，解压失败（%1）").arg(produced));
        return std::nullopt;
    }
    if (static_cast<qint64>(produced) != decompressedSize)
    {
        setFormatError(error, QStringLiteral("LZ4 解出 %1 字节，与声明的 %2 字节不符")
                                  .arg(produced)
                                  .arg(decompressedSize));
        return std::nullopt;
    }
    return output;
}
}  // namespace my_dock::wallpaper::format
