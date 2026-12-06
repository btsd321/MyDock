/**
 * @file   FrameBufferPool.cpp
 * @brief  定长帧像素缓冲池实现：Boost.Pool 分档 + QImage cleanup 回调归还。
 *
 * @details
 * - 分档键是块字节数（`width × 4 × height`，与格式无关：32 位格式每像素字节数相同），
 *   每档一个 `boost::pool<>`，`next_size = maxIdle` 让每次扩容最多多出上限那么多块；
 * - 取块时优先用池内空闲块，没有空闲块就让 `boost::pool<>` 新建（不阻塞、不丢帧）；
 * - 归还走 `QImage` 的 cleanup 回调：块被归还后如果空闲块超过上限，整档 `purge_memory()`
 *   把完全空闲的块还给系统，常驻内存因此有界；
 * - 归还句柄（`BlockToken`）持有该档的 `shared_ptr`，所以图像比池对象活得久也不会悬垂。
 */
#include <QMutex>
#include <QMutexLocker>
#include <QHash>
#include <boost/pool/pool.hpp>
#include <memory>
#include <utility>

#include "ipc/FrameBufferPool.hpp"

namespace my_dock::ipc
{
namespace
{
/**
 * @brief 32 位像素格式每像素字节数。
 * @param format 像素格式。
 * @return 4；不是 32 位格式返回 0。
 */
qint32 bytesPerPixelFor(QImage::Format format)
{
    switch (format)
    {
        case QImage::Format_ARGB32:
        case QImage::Format_ARGB32_Premultiplied:
        case QImage::Format_RGB32:
        case QImage::Format_RGBA8888:
        case QImage::Format_RGBA8888_Premultiplied:
            return 4;
        default:
            return 0;
    }
}

/**
 * @brief 一档块大小的池与统计。
 */
struct PoolEntry
{
    /**
     * @brief 建一档池。
     * @param blockBytes 单块字节数。
     * @param maxIdle 空闲块上限，同时作为 `boost::pool<>` 的 next_size。
     */
    PoolEntry(qsizetype blockBytes, qint32 maxIdle)
        : pool(static_cast<std::size_t>(blockBytes), static_cast<std::size_t>(maxIdle), 0),
          maxIdle(maxIdle)
    {
    }

    boost::pool<> pool;      ///< 置长块池
    qint32 maxIdle{1};       ///< 空闲块上限
    qsizetype idle{0};       ///< 当前空闲块数
    quint64 reuse{0};        ///< 复用次数
    quint64 created{0};      ///< 新建次数
    QMutex mutex;            ///< 保护本档（可能被图像的回调与池的取块并发访问）
};

/**
 * @brief 一次取块的归还句柄，挂在 QImage 的 cleanupInfo 上。
 */
struct BlockToken
{
    std::shared_ptr<PoolEntry> entry;  ///< 块所属的档（图像可能比池活得久，因此共享持有）
    void* block{nullptr};              ///< 块地址
};

/**
 * @brief QImage 的 cleanup 回调：把块归还到所属档。
 * @param info `BlockToken*`。
 */
void releaseBlock(void* info)
{
    auto* token = static_cast<BlockToken*>(info);
    if (token == nullptr)
    {
        return;
    }
    {
        const QMutexLocker locker(&token->entry->mutex);
        token->entry->pool.free(token->block);
        ++token->entry->idle;
        if (token->entry->idle > token->entry->maxIdle)
        {
            // 超过上限：把完全空闲的块还给系统，空闲计数从零重来
            token->entry->pool.purge_memory();
            token->entry->idle = 0;
        }
    }
    delete token;
}

/**
 * @brief 按尺寸与格式算块字节数。
 * @param size 图像尺寸。
 * @param format 像素格式。
 * @return 块字节数；尺寸无效或格式不支持返回 -1。
 */
qsizetype blockBytesFor(const QSize& size, QImage::Format format)
{
    const qint32 bytesPerPixel = bytesPerPixelFor(format);
    if (bytesPerPixel == 0 || size.isEmpty())
    {
        return -1;
    }
    return qsizetype{size.width()} * bytesPerPixel * qsizetype{size.height()};
}
}  // namespace

/**
 * @brief 池的内部状态：块字节数 → 档位。
 */
struct FrameBufferPool::Impl
{
    qint32 maxIdlePerSize{kFramePoolMaxIdlePerSize};        ///< 每档空闲块上限
    QHash<qsizetype, std::shared_ptr<PoolEntry>> entries;   ///< 分档
    QMutex entriesMutex;                                    ///< 保护 entries

    /**
     * @brief 取（或建）指定块大小的档位。
     * @param blockBytes 块字节数。
     * @return 档位（共享持有）。
     */
    std::shared_ptr<PoolEntry> entryFor(qsizetype blockBytes);
};

std::shared_ptr<PoolEntry> FrameBufferPool::Impl::entryFor(qsizetype blockBytes)
{
    const QMutexLocker locker(&entriesMutex);
    const auto existing = entries.constFind(blockBytes);
    if (existing != entries.constEnd())
    {
        return existing.value();
    }
    auto entry = std::make_shared<PoolEntry>(blockBytes, maxIdlePerSize);
    entries.insert(blockBytes, entry);
    return entry;
}

FrameBufferPool::FrameBufferPool(qint32 maxIdlePerSize) : m_impl(std::make_unique<Impl>())
{
    m_impl->maxIdlePerSize = qMax<qint32>(1, maxIdlePerSize);
}

FrameBufferPool::~FrameBufferPool() = default;

QImage FrameBufferPool::acquire(const QSize& size, QImage::Format format)
{
    const qsizetype blockBytes = blockBytesFor(size, format);
    if (m_impl == nullptr || blockBytes <= 0)
    {
        return QImage();
    }
    const std::shared_ptr<PoolEntry> entry = m_impl->entryFor(blockBytes);
    const qsizetype bytesPerLine = qsizetype{size.width()} * bytesPerPixelFor(format);
    void* block = nullptr;
    bool reused = false;
    {
        const QMutexLocker locker(&entry->mutex);
        if (entry->idle > 0)
        {
            block = entry->pool.malloc();
            if (block != nullptr)
            {
                --entry->idle;
                reused = true;
            }
        }
        if (block == nullptr)
        {
            block = entry->pool.malloc();
        }
        if (block == nullptr)
        {
            return QImage();
        }
        if (reused)
        {
            ++entry->reuse;
        }
        else
        {
            ++entry->created;
        }
    }

    auto token = std::make_unique<BlockToken>();
    token->entry = entry;
    token->block = block;
    return QImage(static_cast<uchar*>(block), size.width(), size.height(), bytesPerLine, format,
                  &releaseBlock, token.release());
}

qsizetype FrameBufferPool::idleCount(const QSize& size, QImage::Format format) const
{
    const qsizetype blockBytes = blockBytesFor(size, format);
    if (m_impl == nullptr || blockBytes <= 0)
    {
        return 0;
    }
    std::shared_ptr<PoolEntry> entry;
    {
        const QMutexLocker locker(&m_impl->entriesMutex);
        const auto found = m_impl->entries.constFind(blockBytes);
        if (found == m_impl->entries.constEnd())
        {
            return 0;
        }
        entry = found.value();
    }
    const QMutexLocker locker(&entry->mutex);
    return entry->idle;
}

quint64 FrameBufferPool::reuseCount() const
{
    QHash<qsizetype, std::shared_ptr<PoolEntry>> snapshot;
    {
        const QMutexLocker locker(&m_impl->entriesMutex);
        snapshot = m_impl->entries;
    }
    quint64 total = 0;
    for (const auto& entry : snapshot)
    {
        const QMutexLocker locker(&entry->mutex);
        total += entry->reuse;
    }
    return total;
}

quint64 FrameBufferPool::createCount() const
{
    QHash<qsizetype, std::shared_ptr<PoolEntry>> snapshot;
    {
        const QMutexLocker locker(&m_impl->entriesMutex);
        snapshot = m_impl->entries;
    }
    quint64 total = 0;
    for (const auto& entry : snapshot)
    {
        const QMutexLocker locker(&entry->mutex);
        total += entry->created;
    }
    return total;
}

FrameBufferPool& sharedFrameBufferPool()
{
    static FrameBufferPool pool;
    return pool;
}
}  // namespace my_dock::ipc
