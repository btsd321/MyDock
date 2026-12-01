/**
 * @file   ByteReader.hpp
 * @brief  带边界检查的小端只读字节视图：解析 PKG / TEX 等不可信二进制的唯一入口。
 *
 * @details
 * 创意工坊文件是不可信输入：所有读取都先检查剩余长度，越界时不读、不前移，并把读取器置为
 * 失败态（`ok() == false`）。调用方可以连续读完一个结构体后只检查一次 `ok()`，
 * 失败后的读取一律返回零值，不会访问越界内存。
 *
 * @note
 * - C++17 没有 `std::span`，这里自带一个只读视图；不持有数据，调用方保证缓冲区存活。
 * - 只支持小端（WE 的文件格式与 x64 一致），按字节拼装，不做未对齐的指针强转。
 */
#pragma once

#include <QByteArray>
#include <QtGlobal>
#include <cstring>

namespace my_dock::wallpaper::format
{
/**
 * @brief 小端字节读取器。
 */
class ByteReader final
{
public:
    /**
     * @brief 包装一段字节。
     * @param data 起始地址；可以为 nullptr（此时 size 必须为 0）。
     * @param size 字节数。
     */
    ByteReader(const char* data, qsizetype size) : m_data(data), m_size(size < 0 ? 0 : size)
    {
    }

    /**
     * @brief 包装一个 QByteArray（不拷贝）。
     * @param bytes 字节数组，必须比读取器活得久。
     */
    explicit ByteReader(const QByteArray& bytes) : ByteReader(bytes.constData(), bytes.size())
    {
    }

    /// @brief 禁止绑定临时 QByteArray：视图不持有数据，临时对象销毁后指针会悬垂。
    ByteReader(QByteArray&& bytes) = delete;

    /// @brief 之前的读取是否全部成功。
    bool ok() const
    {
        return m_ok;
    }

    /// @brief 当前读取位置（字节）。
    qsizetype position() const
    {
        return m_pos;
    }

    /// @brief 剩余可读字节数。
    qsizetype remaining() const
    {
        return m_size - m_pos;
    }

    /// @brief 总字节数。
    qsizetype size() const
    {
        return m_size;
    }

    /**
     * @brief 跳到绝对位置。
     * @param position 目标位置，必须在 [0, size] 内。
     * @return 成功返回 true；越界时置失败态并返回 false。
     */
    bool seek(qsizetype position)
    {
        if (!m_ok || position < 0 || position > m_size)
        {
            m_ok = false;
            return false;
        }
        m_pos = position;
        return true;
    }

    /**
     * @brief 跳过若干字节。
     * @param count 字节数，不得为负。
     * @return 成功返回 true。
     */
    bool skip(qsizetype count)
    {
        if (!require(count))
        {
            return false;
        }
        m_pos += count;
        return true;
    }

    /// @brief 读一个无符号字节；失败返回 0。
    quint8 u8()
    {
        return static_cast<quint8>(readLittleEndian(1));
    }

    /// @brief 读小端 uint16；失败返回 0。
    quint16 u16()
    {
        return static_cast<quint16>(readLittleEndian(2));
    }

    /// @brief 读小端 uint32；失败返回 0。
    quint32 u32()
    {
        return static_cast<quint32>(readLittleEndian(4));
    }

    /// @brief 读小端 int32；失败返回 0。
    qint32 i32()
    {
        return static_cast<qint32>(u32());
    }

    /// @brief 读小端 uint64；失败返回 0。
    quint64 u64()
    {
        return readLittleEndian(8);
    }

    /// @brief 读小端 IEEE754 单精度浮点；失败返回 0。
    float f32()
    {
        const quint32 bits = u32();
        float value = 0.0F;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    /**
     * @brief 读若干字节（拷贝）。
     * @param count 字节数，不得为负。
     * @return 读到的字节；越界返回空数组并置失败态。
     */
    QByteArray bytes(qsizetype count)
    {
        if (!require(count))
        {
            return {};
        }
        QByteArray out(m_data + m_pos, count);
        m_pos += count;
        return out;
    }

    /**
     * @brief 取若干字节的子视图（不拷贝）。
     * @param count 字节数。
     * @return 子读取器；越界时返回失败态的空读取器，并置本读取器为失败态。
     */
    ByteReader sub(qsizetype count)
    {
        if (!require(count))
        {
            // 子读取器也要带上失败态：调用方只看子视图的 ok() 时不能把越界当成功
            ByteReader failed(nullptr, 0);
            failed.m_ok = false;
            return failed;
        }
        ByteReader view(m_data + m_pos, count);
        m_pos += count;
        return view;
    }

    /**
     * @brief 读以 NUL 结尾的字符串（不含 NUL，读取器越过 NUL）。
     * @param maxLength 最多扫描的字节数（不含 NUL），防止在没有 NUL 的数据里扫到底。
     * @return 字符串字节；找不到 NUL 时返回空并置失败态。
     */
    QByteArray cString(qsizetype maxLength)
    {
        if (!m_ok)
        {
            return {};
        }
        const qsizetype limit = qMin(remaining(), maxLength + 1);
        for (qsizetype index = 0; index < limit; ++index)
        {
            if (m_data[m_pos + index] == '\0')
            {
                QByteArray out(m_data + m_pos, index);
                m_pos += index + 1;
                return out;
            }
        }
        m_ok = false;
        return {};
    }

    /**
     * @brief 读「int32 长度前缀 + 字节」形式的字符串（PKG 的 magic 与条目路径）。
     * @param maxLength 允许的最大长度。
     * @return 字符串字节；长度为负、超过上限或越界时返回空并置失败态。
     */
    QByteArray lengthPrefixed(qsizetype maxLength)
    {
        const qint32 length = i32();
        if (!m_ok || length < 0 || length > maxLength)
        {
            m_ok = false;
            return {};
        }
        return bytes(length);
    }

private:
    /**
     * @brief 检查剩余长度是否够读。
     * @param count 要读的字节数。
     * @return 够读返回 true；不够或已失败时置失败态并返回 false。
     */
    bool require(qsizetype count)
    {
        if (!m_ok || count < 0 || count > remaining())
        {
            m_ok = false;
            return false;
        }
        return true;
    }

    /**
     * @brief 按小端读 1..8 字节的无符号整数。
     * @param width 字节数。
     * @return 整数值；越界返回 0。
     */
    quint64 readLittleEndian(qsizetype width)
    {
        if (!require(width))
        {
            return 0;
        }
        quint64 value = 0;
        for (qsizetype index = 0; index < width; ++index)
        {
            value |= static_cast<quint64>(static_cast<quint8>(m_data[m_pos + index]))
                     << (8 * index);
        }
        m_pos += width;
        return value;
    }

    const char* m_data{nullptr};  ///< 数据起始（不拥有）
    qsizetype m_size{0};          ///< 总字节数
    qsizetype m_pos{0};           ///< 当前位置
    bool m_ok{true};              ///< 是否没有发生过越界
};
}  // namespace my_dock::wallpaper::format
