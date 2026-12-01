/**
 * @file   PkgArchive.cpp
 * @brief  PKG 容器实现：索引解析、大小写不敏感查找、按条目读取与 LZ4 链解压。
 *
 * @details
 * - 从文件打开时只读文件头：先读 64 KiB，索引没读完再按 1 MiB、8 MiB、索引理论上限依次扩大；
 *   只有「头读短了」才扩大重读，magic / 条目数 / 路径长度非法直接失败；
 * - 条目数据按需 `seek + read`，不把整个 pkg 读进内存；
 * - LZ4 链在读条目时识别：int64 原始大小之后的 [解压大小][压缩大小][块] 序列必须恰好占满
 *   整个条目、且原始大小大于存储长度（压缩只会变小），否则按原样存储处理。
 *
 * @note
 * - 文件句柄的 seek 与 read 不是原子的，`readEntry()` 用互斥锁串行化，可以跨线程调用；
 * - 偏移与长度一律用 qint64 运算，uint32 字段相加不会溢出。
 */

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QtGlobal>
#include <array>
#include <limits>
#include <utility>

#include "wallpaper/format/ByteReader.hpp"
#include "wallpaper/format/FormatError.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/Lz4Block.hpp"
#include "wallpaper/format/PkgArchive.hpp"

namespace my_dock::wallpaper::format
{
namespace
{
using detail::setFormatError;

/// magic 固定为 `PKGV` 加 4 位数字。
constexpr qsizetype kPkgMagicBytes = 8;

/// magic 的固定前缀长度（`PKGV`）。
constexpr qsizetype kPkgMagicPrefixBytes = 4;

/// LZ4 链头：int64 原始大小。
constexpr qint64 kLz4ChainHeaderBytes = 8;

/// 索引的理论上限：magic 与条目数，加上每个条目的「长度前缀 + 最长路径 + 偏移 + 长度」。
constexpr qint64 kMaxPkgIndexBytes =
    4 + kMaxPkgPathBytes + 4 + qint64{kMaxPkgEntries} * (4 + kMaxPkgPathBytes + 4 + 4);

/// 从文件读索引时的头块梯度：64 KiB 覆盖实际遇到的全部 pkg，后面几级只为异常大的索引。
constexpr std::array<qint64, 4> kHeadReadSteps{qint64{64} * 1024, qint64{1024} * 1024,
                                               qint64{8} * 1024 * 1024, kMaxPkgIndexBytes};

/**
 * @brief 解析索引的结果种类。
 */
enum class IndexStatus
{
    Ok,         ///< 解析成功
    Truncated,  ///< 头块读短了（文件版可以扩大重读）
    Invalid     ///< 格式错误，不再重试
};

/**
 * @brief 解析出的索引。
 */
struct ParsedIndex
{
    QString version;          ///< magic
    QList<PkgEntry> entries;  ///< 条目，偏移已换成文件内绝对偏移
};

/**
 * @brief 判断 magic 是否形如 `PKGV0022`。
 * @param magic magic 字节。
 * @return 是返回 true。
 */
bool isPkgMagic(const QByteArray& magic)
{
    if (magic.size() != kPkgMagicBytes || !magic.startsWith("PKGV"))
    {
        return false;
    }
    for (qsizetype index = kPkgMagicPrefixBytes; index < kPkgMagicBytes; ++index)
    {
        const char digit = magic.at(index);
        if (digit < '0' || digit > '9')
        {
            return false;
        }
    }
    return true;
}

/**
 * @brief 读一个「int32 长度前缀 + 字节」字段（magic 或路径）。
 * @param reader 读取器。
 * @param out 输出字节。
 * @param what 字段名，用于错误文案。
 * @param error 失败原因，可为 nullptr。
 * @return 读短返回 `Truncated`；长度非法返回 `Invalid`。
 * @note 不用 `ByteReader::lengthPrefixed()`：它把「长度非法」和「读短了」都表现为失败态，
 *       文件版需要区分两者才能决定是否扩大头块重读。
 */
IndexStatus readSizedField(ByteReader& reader, QByteArray* out, const QString& what, QString* error)
{
    const qint32 length = reader.i32();
    if (!reader.ok())
    {
        return IndexStatus::Truncated;
    }
    if (length <= 0 || length > kMaxPkgPathBytes)
    {
        setFormatError(error, QStringLiteral("PKG %1 长度非法：%2").arg(what).arg(length));
        return IndexStatus::Invalid;
    }
    *out = reader.bytes(length);
    return reader.ok() ? IndexStatus::Ok : IndexStatus::Truncated;
}

/**
 * @brief 读全部条目记录（路径 + 偏移 + 长度）。
 * @param reader 读取器，位于条目数之后。
 * @param count 条目数，已校验范围。
 * @param entries 输出条目，偏移仍相对索引结束处。
 * @param error 失败原因，可为 nullptr。
 * @return 解析状态。
 */
IndexStatus readEntryRecords(ByteReader& reader, qint32 count, QList<PkgEntry>* entries,
                             QString* error)
{
    entries->reserve(count);
    for (qint32 index = 0; index < count; ++index)
    {
        QByteArray path;
        const IndexStatus status = readSizedField(reader, &path, QStringLiteral("条目路径"), error);
        if (status != IndexStatus::Ok)
        {
            return status;
        }
        PkgEntry entry;
        entry.path = QString::fromUtf8(path);
        entry.offset = static_cast<qint64>(reader.u32());
        entry.length = static_cast<qint64>(reader.u32());
        if (!reader.ok())
        {
            return IndexStatus::Truncated;
        }
        entries->append(entry);
    }
    return IndexStatus::Ok;
}

/**
 * @brief 从头块解析索引并核对条目范围。
 * @param head 文件开头的若干字节（内存版是整个文件）。
 * @param fileSize 文件总大小，用于核对条目是否越界。
 * @param index 输出索引。
 * @param error 失败原因，可为 nullptr。
 * @return 解析状态；`Truncated` 时不写 error，由调用方决定是否重试。
 */
IndexStatus parseIndex(const QByteArray& head, qint64 fileSize, ParsedIndex* index, QString* error)
{
    ByteReader reader(head);
    QByteArray magic;
    IndexStatus status = readSizedField(reader, &magic, QStringLiteral("magic"), error);
    if (status != IndexStatus::Ok)
    {
        return status;
    }
    if (!isPkgMagic(magic))
    {
        setFormatError(error, QStringLiteral("不是 PKG 文件（magic 不对）"));
        return IndexStatus::Invalid;
    }
    const qint32 count = reader.i32();
    if (!reader.ok())
    {
        return IndexStatus::Truncated;
    }
    if (count < 0 || count > kMaxPkgEntries)
    {
        setFormatError(error, QStringLiteral("PKG 条目数非法：%1").arg(count));
        return IndexStatus::Invalid;
    }
    QList<PkgEntry> entries;
    status = readEntryRecords(reader, count, &entries, error);
    if (status != IndexStatus::Ok)
    {
        return status;
    }
    // 偏移相对索引结束处；换成绝对偏移后逐条核对不越过文件末尾
    const qint64 dataStart = static_cast<qint64>(reader.position());
    for (PkgEntry& entry : entries)
    {
        entry.offset += dataStart;
        if (entry.offset + entry.length > fileSize)
        {
            setFormatError(error, QStringLiteral("PKG 条目越界：%1").arg(entry.path));
            return IndexStatus::Invalid;
        }
    }
    index->version = QString::fromLatin1(magic);
    index->entries = std::move(entries);
    return IndexStatus::Ok;
}

/**
 * @brief 把包内路径规整成查找键：`\` 换成 `/`，去掉开头的 `/`，转小写。
 * @param path 包内路径。
 * @return 查找键。
 */
QString lookupKey(const QString& path)
{
    QString key = path;
    key.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (key.startsWith(QLatin1Char('/')))
    {
        key.remove(0, 1);
    }
    return key.toLower();
}

/**
 * @brief 判断条目数据是否是恰好占满条目的 LZ4 链。
 * @param data 条目的存储字节。
 * @return 是则返回原始大小，否则返回 `nullopt`（按原样存储处理）。
 */
std::optional<qint64> probeLz4Chain(const QByteArray& data)
{
    const qint64 length = static_cast<qint64>(data.size());
    if (length < kLz4ChainHeaderBytes)
    {
        return std::nullopt;
    }
    ByteReader reader(data);
    const quint64 original = reader.u64();
    // 压缩只会变小；原始大小不大于存储长度的不可能是压缩链
    constexpr quint64 kMaxChainOriginal = std::numeric_limits<qint32>::max();
    if (original <= static_cast<quint64>(length) || original > kMaxChainOriginal)
    {
        return std::nullopt;
    }
    const qint64 originalSize = static_cast<qint64>(original);
    qint64 total = 0;
    while (total < originalSize)
    {
        const qint32 uncompressed = reader.i32();
        const qint32 compressed = reader.i32();
        if (!reader.ok() || uncompressed <= 0 || compressed <= 0 || !reader.skip(compressed))
        {
            return std::nullopt;
        }
        total += uncompressed;
    }
    if (total != originalSize || reader.remaining() != 0)
    {
        return std::nullopt;
    }
    return originalSize;
}

/**
 * @brief 解压一条 LZ4 链。
 * @param data 条目的存储字节（已通过 `probeLz4Chain()`）。
 * @param originalSize 链头声明的原始大小。
 * @param path 条目路径，用于错误文案。
 * @param error 失败原因，可为 nullptr。
 * @return 解压结果；超过上限或块损坏返回 `nullopt`。
 */
std::optional<QByteArray> decompressLz4Chain(const QByteArray& data, qint64 originalSize,
                                             const QString& path, QString* error)
{
    if (originalSize > kMaxPkgEntryBytes)
    {
        setFormatError(
            error, QStringLiteral("PKG 条目解压后过大：%1（%2 字节）").arg(path).arg(originalSize));
        return std::nullopt;
    }
    ByteReader reader(data);
    reader.skip(kLz4ChainHeaderBytes);
    QByteArray output;
    output.reserve(static_cast<qsizetype>(originalSize));
    while (static_cast<qint64>(output.size()) < originalSize)
    {
        const qint32 uncompressed = reader.i32();
        const qint32 compressed = reader.i32();
        const QByteArray block = reader.bytes(compressed);
        if (!reader.ok() || uncompressed <= 0 ||
            static_cast<qint64>(output.size()) + uncompressed > originalSize)
        {
            setFormatError(error, QStringLiteral("PKG 条目的 LZ4 链损坏：%1").arg(path));
            return std::nullopt;
        }
        QString blockError;
        const std::optional<QByteArray> chunk =
            decompressLz4Block(block, uncompressed, &blockError);
        if (!chunk.has_value())
        {
            setFormatError(error, QStringLiteral("PKG 条目 %1 解压失败：%2").arg(path, blockError));
            return std::nullopt;
        }
        output.append(*chunk);
    }
    return output;
}
}  // namespace

/**
 * @brief PkgArchive 的内部状态：索引 + 数据来源（文件句柄或内存字节）。
 */
struct PkgArchive::Impl
{
    QString version;                   ///< magic
    QList<PkgEntry> entries;           ///< 索引顺序的条目
    QHash<QString, qsizetype> lookup;  ///< 规整后的路径 → 条目下标（同名取第一个）
    qint64 dataSize{0};                ///< 文件或内存数据的总字节数
    QByteArray bytes;                  ///< 内存版的整包数据；文件版为空
    std::unique_ptr<QFile> file;       ///< 文件版的句柄；内存版为空
    QMutex fileMutex;                  ///< 串行化文件句柄上的 seek + read

    /**
     * @brief 用解析好的索引填充条目与查找表。
     * @param index 索引。
     */
    void adopt(ParsedIndex index)
    {
        version = std::move(index.version);
        entries = std::move(index.entries);
        lookup.reserve(entries.size());
        for (qsizetype position = 0; position < entries.size(); ++position)
        {
            const QString key = lookupKey(entries.at(position).path);
            if (!lookup.contains(key))
            {
                lookup.insert(key, position);
            }
        }
    }
};

std::unique_ptr<PkgArchive> PkgArchive::open(const QString& path, QString* error)
{
    auto impl = std::make_unique<Impl>();
    impl->file = std::make_unique<QFile>(path);
    QFile& file = *impl->file;
    const QString fileName = QFileInfo(path).fileName();
    if (!file.open(QIODevice::ReadOnly))
    {
        setFormatError(error, QStringLiteral("无法打开 %1：%2").arg(fileName, file.errorString()));
        return nullptr;
    }
    impl->dataSize = file.size();

    ParsedIndex index;
    IndexStatus status = IndexStatus::Truncated;
    for (const qint64 step : kHeadReadSteps)
    {
        const qint64 take = qMin(step, impl->dataSize);
        if (!file.seek(0))
        {
            setFormatError(error,
                           QStringLiteral("无法定位 %1：%2").arg(fileName, file.errorString()));
            return nullptr;
        }
        const QByteArray head = file.read(take);
        if (static_cast<qint64>(head.size()) != take)
        {
            setFormatError(error,
                           QStringLiteral("读取 %1 失败：%2").arg(fileName, file.errorString()));
            return nullptr;
        }
        status = parseIndex(head, impl->dataSize, &index, error);
        if (status != IndexStatus::Truncated || take >= impl->dataSize)
        {
            break;
        }
    }
    if (status == IndexStatus::Truncated)
    {
        setFormatError(error, QStringLiteral("%1 的 PKG 索引被截断或超过上限").arg(fileName));
        return nullptr;
    }
    if (status != IndexStatus::Ok)
    {
        return nullptr;
    }
    impl->adopt(std::move(index));
    // 构造函数是私有的，std::make_unique 无法调用；这里由 unique_ptr 立即接管所有权
    return std::unique_ptr<PkgArchive>(new PkgArchive(std::move(impl)));
}

std::unique_ptr<PkgArchive> PkgArchive::fromBytes(QByteArray bytes, QString* error)
{
    auto impl = std::make_unique<Impl>();
    impl->bytes = std::move(bytes);
    impl->dataSize = static_cast<qint64>(impl->bytes.size());
    ParsedIndex index;
    const IndexStatus status = parseIndex(impl->bytes, impl->dataSize, &index, error);
    if (status == IndexStatus::Truncated)
    {
        setFormatError(error, QStringLiteral("PKG 索引被截断"));
        return nullptr;
    }
    if (status != IndexStatus::Ok)
    {
        return nullptr;
    }
    impl->adopt(std::move(index));
    // 构造函数是私有的，std::make_unique 无法调用；这里由 unique_ptr 立即接管所有权
    return std::unique_ptr<PkgArchive>(new PkgArchive(std::move(impl)));
}

PkgArchive::PkgArchive(std::unique_ptr<Impl> impl) : m_impl(std::move(impl))
{
}

PkgArchive::~PkgArchive() = default;

QString PkgArchive::version() const
{
    return m_impl->version;
}

const QList<PkgEntry>& PkgArchive::entries() const
{
    return m_impl->entries;
}

std::optional<PkgEntry> PkgArchive::find(const QString& path) const
{
    const auto it = m_impl->lookup.constFind(lookupKey(path));
    if (it == m_impl->lookup.cend())
    {
        return std::nullopt;
    }
    return m_impl->entries.at(it.value());
}

std::optional<QByteArray> PkgArchive::readEntry(const PkgEntry& entry, QString* error) const
{
    // 条目可能由调用方自行构造，不能只信任索引里核对过的值
    if (entry.offset < 0 || entry.length < 0 || entry.offset > m_impl->dataSize ||
        entry.length > m_impl->dataSize - entry.offset)
    {
        setFormatError(error, QStringLiteral("PKG 条目越界：%1").arg(entry.path));
        return std::nullopt;
    }
    if (entry.length > kMaxPkgEntryBytes)
    {
        setFormatError(
            error, QStringLiteral("PKG 条目过大：%1（%2 字节）").arg(entry.path).arg(entry.length));
        return std::nullopt;
    }

    QByteArray stored;
    if (m_impl->file)
    {
        const QMutexLocker locker(&m_impl->fileMutex);
        QFile& file = *m_impl->file;
        if (!file.seek(entry.offset))
        {
            setFormatError(error, QStringLiteral("无法定位 PKG 条目：%1").arg(entry.path));
            return std::nullopt;
        }
        stored = file.read(entry.length);
        if (static_cast<qint64>(stored.size()) != entry.length)
        {
            setFormatError(error, QStringLiteral("读取 PKG 条目失败：%1").arg(entry.path));
            return std::nullopt;
        }
    }
    else
    {
        stored = m_impl->bytes.mid(static_cast<qsizetype>(entry.offset),
                                   static_cast<qsizetype>(entry.length));
    }

    const std::optional<qint64> originalSize = probeLz4Chain(stored);
    if (!originalSize.has_value())
    {
        return stored;
    }
    return decompressLz4Chain(stored, *originalSize, entry.path, error);
}

std::optional<QByteArray> PkgArchive::read(const QString& path, QString* error) const
{
    const std::optional<PkgEntry> entry = find(path);
    if (!entry.has_value())
    {
        setFormatError(error, QStringLiteral("PKG 中没有条目：%1").arg(path));
        return std::nullopt;
    }
    return readEntry(*entry, error);
}
}  // namespace my_dock::wallpaper::format
