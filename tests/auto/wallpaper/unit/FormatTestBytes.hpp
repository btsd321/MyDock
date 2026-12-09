/**
 * @file   FormatTestBytes.hpp
 * @brief  壁纸格式解析单测共用的字节构造工具：小端写入器、PKG / TEX / LZ4 链合成。
 *
 * @details
 * 单测不依赖任何真实创意工坊文件：PKG 索引、TEX 头与 mip、LZ4 链都由这里按格式拼出来，
 * 再按需截断、改坏某个字段，覆盖解析器的失败路径。
 *
 * @note LZ4 压缩用 lz4 库的 `LZ4_compress_default`，保证生成的块能被正式实现解开。
 */
#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QtGlobal>
#include <cstring>

#include <lz4.h>

namespace my_dock::wallpaper::format::testing
{
/**
 * @brief 小端字节写入器。
 */
class ByteWriter final
{
public:
    /**
     * @brief 写 int32。
     * @param value 值。
     * @return 自身，便于连写。
     */
    ByteWriter& i32(qint32 value)
    {
        return u32(static_cast<quint32>(value));
    }

    /**
     * @brief 写 uint32。
     * @param value 值。
     * @return 自身。
     */
    ByteWriter& u32(quint32 value)
    {
        for (qint32 shift = 0; shift < 32; shift += 8)
        {
            m_bytes.append(static_cast<char>((value >> shift) & 0xFFU));
        }
        return *this;
    }

    /**
     * @brief 写 uint16。
     * @param value 值。
     * @return 自身。
     */
    ByteWriter& u16(quint16 value)
    {
        for (qint32 shift = 0; shift < 16; shift += 8)
        {
            m_bytes.append(static_cast<char>((value >> shift) & 0xFFU));
        }
        return *this;
    }

    /**
     * @brief 写 uint64。
     * @param value 值。
     * @return 自身。
     */
    ByteWriter& u64(quint64 value)
    {
        for (qint32 shift = 0; shift < 64; shift += 8)
        {
            m_bytes.append(static_cast<char>((value >> shift) & 0xFFU));
        }
        return *this;
    }

    /**
     * @brief 写 IEEE754 单精度浮点（TEXS 帧表字段就是 float，这里按格式原样写）。
     * @param value 值。
     * @return 自身。
     */
    ByteWriter& f32(float value)
    {
        quint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        return u32(bits);
    }

    /**
     * @brief 原样追加字节。
     * @param bytes 字节。
     * @return 自身。
     */
    ByteWriter& raw(const QByteArray& bytes)
    {
        m_bytes.append(bytes);
        return *this;
    }

    /**
     * @brief 写 NUL 结尾字符串（TEX 的 magic）。
     * @param text 字符串。
     * @return 自身。
     */
    ByteWriter& cString(const QByteArray& text)
    {
        m_bytes.append(text);
        m_bytes.append('\0');
        return *this;
    }

    /**
     * @brief 写「int32 长度前缀 + 字节」（PKG 的 magic 与路径）。
     * @param text 字符串。
     * @return 自身。
     */
    ByteWriter& sized(const QByteArray& text)
    {
        i32(static_cast<qint32>(text.size()));
        return raw(text);
    }

    /// @brief 已写入的字节。
    const QByteArray& bytes() const
    {
        return m_bytes;
    }

private:
    QByteArray m_bytes;  ///< 已写入的字节
};

/// 包内条目：路径 + 存储字节。
using PkgFile = QPair<QByteArray, QByteArray>;

/**
 * @brief 拼一个 PKG：索引 + 依次排列的条目数据。
 * @param files 条目列表。
 * @param magic 版本 magic。
 * @return 整个 pkg 的字节。
 */
inline QByteArray makePkg(const QList<PkgFile>& files, const QByteArray& magic = "PKGV0022")
{
    ByteWriter index;
    index.sized(magic).i32(static_cast<qint32>(files.size()));
    quint32 offset = 0;
    QByteArray data;
    for (const PkgFile& file : files)
    {
        index.sized(file.first).u32(offset).u32(static_cast<quint32>(file.second.size()));
        offset += static_cast<quint32>(file.second.size());
        data.append(file.second);
    }
    return index.bytes() + data;
}

/**
 * @brief 用 lz4 库压缩一个块。
 * @param source 原始字节。
 * @return 压缩后的块。
 */
inline QByteArray lz4Compress(const QByteArray& source)
{
    // C 接口边界：lz4 以 int 传长度
    const int bound = LZ4_compressBound(static_cast<int>(source.size()));
    QByteArray out(bound, Qt::Uninitialized);
    const int written = LZ4_compress_default(source.constData(), out.data(),
                                             static_cast<int>(source.size()), bound);
    out.resize(written);
    return out;
}

/**
 * @brief 把原始字节拼成 PKG 条目的 LZ4 链：int64 原始大小 + 若干 [解压大小][压缩大小][块]。
 * @param source 原始字节。
 * @param blockBytes 每块原始字节数。
 * @return 链的字节。
 */
inline QByteArray makeLz4Chain(const QByteArray& source, qsizetype blockBytes)
{
    ByteWriter chain;
    chain.u64(static_cast<quint64>(source.size()));
    for (qsizetype start = 0; start < source.size(); start += blockBytes)
    {
        const QByteArray piece = source.mid(start, blockBytes);
        const QByteArray block = lz4Compress(piece);
        chain.i32(static_cast<qint32>(piece.size())).i32(static_cast<qint32>(block.size()));
        chain.raw(block);
    }
    return chain.bytes();
}

/**
 * @brief 一段可压缩的测试数据（重复的短模式）。
 * @param size 字节数。
 * @return 数据。
 */
inline QByteArray compressiblePayload(qsizetype size)
{
    QByteArray out;
    out.reserve(size);
    for (qsizetype index = 0; index < size; ++index)
    {
        out.append(static_cast<char>('a' + (index % 7)));
    }
    return out;
}

/**
 * @brief TEX 合成参数。
 */
struct TexSpec
{
    qint32 format{0};            ///< TEXI 格式字段
    quint32 flags{0};            ///< TEXI 标志位
    qint32 textureWidth{0};      ///< 纹理宽
    qint32 textureHeight{0};     ///< 纹理高
    qint32 imageWidth{0};        ///< 图像宽
    qint32 imageHeight{0};       ///< 图像高
    qint32 containerVersion{3};  ///< TEXB 版本（1..4）
    qint32 freeImageFormat{-1};  ///< FreeImage 格式（0003 / 0004）
    qint32 videoFlag{0};         ///< 视频标志（0004）
};

/**
 * @brief 一级 mip 的合成参数。
 */
struct MipSpec
{
    qint32 width{1};          ///< 宽
    qint32 height{1};         ///< 高
    QByteArray pixels;        ///< 原始数据（未压缩）
    bool lz4{false};          ///< 是否 LZ4 压缩存放（0002+）
    qint32 declaredSize{-1};  ///< 声明的解压大小；-1 表示用真实大小
};

/**
 * @brief 写 TEXV / TEXI / TEXB 头（不含图像）。
 * @param writer 写入器。
 * @param spec 参数。
 * @param imageCount 图像数。
 */
inline void writeTexHeader(ByteWriter& writer, const TexSpec& spec, qint32 imageCount)
{
    writer.cString("TEXV0005").cString("TEXI0001");
    writer.i32(spec.format).u32(spec.flags);
    writer.i32(spec.textureWidth).i32(spec.textureHeight);
    writer.i32(spec.imageWidth).i32(spec.imageHeight);
    writer.u32(0xFFD4CBDCU);
    writer.cString(QByteArrayLiteral("TEXB000") + QByteArray::number(spec.containerVersion));
    writer.i32(imageCount);
    if (spec.containerVersion >= 3)
    {
        writer.i32(spec.freeImageFormat);
    }
    if (spec.containerVersion == 4)
    {
        writer.i32(spec.videoFlag);
    }
}

/**
 * @brief 写一级 mip。
 * @param writer 写入器。
 * @param layoutVersion mip 布局版本（1..4）。
 * @param mip 参数。
 */
inline void writeMip(ByteWriter& writer, qint32 layoutVersion, const MipSpec& mip)
{
    if (layoutVersion == 4)
    {
        writer.i32(1).i32(2).cString("{}").i32(1);
    }
    writer.i32(mip.width).i32(mip.height);
    QByteArray stored = mip.pixels;
    if (layoutVersion >= 2)
    {
        if (mip.lz4)
        {
            stored = lz4Compress(mip.pixels);
        }
        const qint32 declared =
            mip.declaredSize >= 0 ? mip.declaredSize : static_cast<qint32>(mip.pixels.size());
        writer.i32(mip.lz4 ? 1 : 0).i32(mip.lz4 ? declared : 0);
    }
    writer.i32(static_cast<qint32>(stored.size())).raw(stored);
}

/**
 * @brief 拼一个只有一张图像的 TEX。
 * @param spec 头参数。
 * @param mips 图像的 mip 列表。
 * @return TEX 字节。
 */
inline QByteArray makeTex(const TexSpec& spec, const QList<MipSpec>& mips)
{
    ByteWriter writer;
    writeTexHeader(writer, spec, 1);
    const bool videoLayout =
        spec.containerVersion == 4 && spec.freeImageFormat == -1 && spec.videoFlag == 1;
    const qint32 layout = spec.containerVersion == 4 && !videoLayout ? 3 : spec.containerVersion;
    writer.i32(static_cast<qint32>(mips.size()));
    for (const MipSpec& mip : mips)
    {
        writeMip(writer, layout, mip);
    }
    return writer.bytes();
}
}  // namespace my_dock::wallpaper::format::testing
