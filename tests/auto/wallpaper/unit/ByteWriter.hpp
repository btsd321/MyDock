/**
 * @file   ByteWriter.hpp
 * @brief  单测用的小端字节写入器（不依赖 LZ4，纯拼字节的用例都能用）。
 *
 * @note 与 FormatTestBytes.hpp 里的 PKG / TEX 合成夹具分开：puppet 模型这类只要拼字节的
 *       用例不必为了一个写入器去链接 lz4 库。
 */
#pragma once

#include <QByteArray>
#include <QtGlobal>
#include <cstring>

namespace my_dock::wallpaper::format::testing
{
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
}  // namespace my_dock::wallpaper::format::testing
