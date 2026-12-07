/**
 * @file   FrameBufferPool.cpp
 * @brief  定长帧像素缓冲池实现：Boost.Pool 分档 + QImage cleanup 回调归还。
 *
 * @details
 * - 分档键是块字节数（`width × 4 × height`，与格式无关：32 位格式每像素字节数相同）；
 *   同一时刻只保留「当前正在用的那个尺寸」一档：帧尺寸变了（分辨率 / DPI / 显示器切换）
 *   就摘掉旧档，旧档里正在飞的图像仍在最后一次 unref 时把块还给旧档，旧档随最后一个
 *   图像一起释放，不会长期占着两块 4K 像素；
 * - 每档的 `boost::pool<>` 用 `next_size = max_size = 1`：一次只分配一块，因此池内空闲块
 *   与 `idle` 计数严格一一对应（`next_size` 预分配出来的块会导致计数与实际不符）；
 * - 取块优先复用空闲块，没有空闲块就让池新建（不阻塞、不丢帧）；
 * - 归还走 `QImage` 的 cleanup 回调：归还后如果空闲块超过上限，`release_memory()` 把这一档
 *   已经没有块在用的 chunk 还给系统，常驻内存因此有界（不能用 `purge_memory()`：它会把仍被
 *   在飞图像占用的 chunk 一起释放，那些图像随后会写已释放内存）；
 * - 归还句柄（`BlockToken`）持有该档的 `shared_ptr`，所以图像比池对象活得久也不会悬垂；
 * - 取块失败（`std::bad_alloc` 或分配不到块）返回空图，异常不会穿过调用方的事件循环。
 */
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <memory>
#include <new>
#include <utility>

#include <boost/pool/pool.hpp>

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
     * @param maxIdle 空闲块上限。
     */
    PoolEntry(qsizetype blockBytes, qint32 maxIdle)
        : pool(static_cast<std::size_t>(blockBytes), 1, 1), maxIdle(maxIdle)
    {
    }

    boost::pool<> pool;  ///< 定长块池（每 chunk 一块，空闲计数才准确）
    qint32 maxIdle{1};   ///< 空闲块上限
    qsizetype idle{0};   ///< 当前空闲块数
    quint64 reuse{0};    ///< 复用次数
    quint64 created{0};  ///< 新建次数
    QMutex mutex;        ///< 保护本档（图像回调与取块可能并发）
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
 * @brief 把一块还给所属档，并在超过空闲上限时整档回收。
 * @param entry 档位。
 * @param block 块地址。
 */
void giveBackBlock(const std::shared_ptr<PoolEntry>& entry, void* block)
{
    const QMutexLocker locker(&entry->mutex);
    entry->pool.free(block);
    ++entry->idle;
    if (entry->idle > entry->maxIdle)
    {
        // release_memory() 只释放「没有任何块在用」的 chunk；purge_memory() 会把仍在使用的
        // chunk 一起释放（Boost 文档原话：Releases *all* memory blocks, even if chunks are
        // still allocated），那会让其他在飞的图像写已释放内存
        entry->pool.release_memory();
        entry->idle = 0;
    }
}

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
    giveBackBlock(token->entry, token->block);
    delete token;
}

/**
 * @brief 取块失败的兜底：块已从池里取出但还没交给 QImage 时用 RAII 还回去。
 */
struct BlockGuard
{
    std::shared_ptr<PoolEntry> entry;  ///< 档位
    void* block{nullptr};              ///< 块地址
    bool armed{true};                  ///< true 表示析构时需要归还

    BlockGuard(std::shared_ptr<PoolEntry> target, void* targetBlock)
        : entry(std::move(target)), block(targetBlock)
    {
    }

    BlockGuard(const BlockGuard&) = delete;
    BlockGuard& operator=(const BlockGuard&) = delete;

    ~BlockGuard()
    {
        if (armed && block != nullptr)
        {
            giveBackBlock(entry, block);
        }
    }
};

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
 * @brief 池的内部状态：只保留当前尺寸的档位。
 */
struct FrameBufferPool::Impl
{
    qint32 maxIdlePerSize{kFramePoolMaxIdlePerSize};       ///< 每档空闲块上限
    QHash<qsizetype, std::shared_ptr<PoolEntry>> entries;  ///< 当前档位（切换尺寸时清空）
    QMutex entriesMutex;                                   ///< 保护 entries

    /**
     * @brief 取（或建）指定块大小的档位；尺寸变化时摘掉旧档。
     * @param blockBytes 块字节数。
     * @return 档位（共享持有）。
     * @note 摘掉的旧档由仍在飞的图像持有，最后一个图像释放时一起释放。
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
    // 帧尺寸变了：旧尺寸不会再用，摘掉旧档，避免每个历史尺寸都常驻两块 4K 像素
    entries.clear();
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
    if (blockBytes <= 0)
    {
        return QImage();
    }
    std::shared_ptr<PoolEntry> entry;
    try
    {
        // 取档位本身也可能分配内存（make_shared）：与取块放进同一条异常边界
        entry = m_impl->entryFor(blockBytes);
    }
    catch (const std::bad_alloc&)
    {
        return QImage();
    }
    const qsizetype bytesPerLine = qsizetype{size.width()} * bytesPerPixelFor(format);

    void* block = nullptr;
    bool reused = false;
    try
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
    catch (const std::bad_alloc&)
    {
        // 池扩不出来：按契约返回空图，由调用方走自己的分配路径
        return QImage();
    }

    // 块已取出：从这里到 QImage 构造成功之间任何失败都要把块还回去（cleanup 回调还没注册）
    BlockGuard guard(entry, block);
    try
    {
        auto token = std::make_unique<BlockToken>();
        token->entry = entry;
        token->block = block;
        const QImage image(static_cast<uchar*>(block), size.width(), size.height(), bytesPerLine,
                           format, &releaseBlock, token.get());
        if (image.isNull())
        {
            return QImage();
        }
        token.release();  // 回调已登记，所有权交给 QImage
        guard.armed = false;
        return image;
    }
    catch (const std::bad_alloc&)
    {
        return QImage();
    }
}

qsizetype FrameBufferPool::idleCount(const QSize& size, QImage::Format format) const
{
    const qsizetype blockBytes = blockBytesFor(size, format);
    if (blockBytes <= 0)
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
