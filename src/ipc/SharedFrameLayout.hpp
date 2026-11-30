/**
 * @file   SharedFrameLayout.hpp
 * @brief  跨进程共享内存帧缓冲的二进制布局契约（三缓冲、无锁发布）。
 *
 * @details
 * 一块文件映射 = 固定 4 KiB 头 + 3 个等长帧槽：
 * ```
 * [0, 4096)                      SharedFrameHeader（其余字节保留为 0）
 * [4096 + i * slotBytes, ...)    帧槽 i（i = 0..2），每行 stride 字节，共 height 行
 * ```
 * 发布协议（单写者 = 辅助进程，单读者 = dock）：
 * 1. 写者从 `{0,1,2}` 里挑一个**既不是当前已发布槽、也不是读者正持有的槽**写入像素；
 * 2. 写完后把 `(sequence << 2) | slot` 以 release 语义写入 `published`；
 * 3. 读者以 acquire 语义读 `published`：sequence 比上次大才拷贝，拷贝前先把槽号以 release
 *    写入 `readerSlot`，拷贝后再读一次 `published` 确认该槽没被重新占用（被占用就丢弃本帧）。
 * 三个槽保证写者永远有一个空闲槽可写，读者永远拿到完整的一帧，不撕裂、不加锁。
 *
 * @note
 * - 头里所有字段对读者都是**不可信输入**：magic / version / generation / 尺寸 / stride
 *   必须与本端期望逐一比对，任一不符就当作「没有新帧」，绝不按头里的尺寸去读内存。
 * - 原子字段用 `std::atomic<quint64>` / `std::atomic<quint32>` 放在共享内存里：要求无锁
 *   （`is_always_lock_free`），下面有 static_assert 保证；两端是同一份二进制布局（x64）。
 * - 像素格式固定为 BGRA8 预乘（与 `QImage::Format_ARGB32_Premultiplied` 在小端上的
 *   内存顺序一致），读者可以零转换地构造 QImage。
 */
#pragma once

#include <QtGlobal>
#include <atomic>
#include <cstddef>

namespace my_dock::ipc
{
/// 头部 magic：ASCII `MDFB`（my_dock frame buffer），小端存储。
inline constexpr quint32 kSharedFrameMagic = 0x4246444DU;

/// 布局版本：头部结构或发布协议变化时加一，两端不一致即拒绝。
inline constexpr quint32 kSharedFrameLayoutVersion = 1;

/// 头部占用的字节数（固定 4 KiB，帧槽按页对齐开始）。
inline constexpr qsizetype kSharedFrameHeaderBytes = 4096;

/// 帧槽个数：三缓冲。
inline constexpr qint32 kSharedFrameSlotCount = 3;

/// 每像素字节数（BGRA8）。
inline constexpr qint32 kSharedFrameBytesPerPixel = 4;

/// `readerSlot` 的「读者未持有任何槽」取值。
inline constexpr quint32 kSharedFrameNoSlot = 0xFFFFFFFFU;

/**
 * @brief 帧像素格式（取值见枚举；头部按此字段校验，不认识的值一律拒绝）。
 */
enum class SharedFramePixelFormat : quint32
{
    Bgra8Premultiplied = 1  ///< 8 位 BGRA，预乘 alpha
};

/**
 * @brief 共享内存头部。
 * @note 只追加字段（放在 `reserved` 之前并同步加大 `kSharedFrameLayoutVersion`），不改既有偏移。
 */
struct SharedFrameHeader
{
    quint32 magic;                     ///< 固定 `kSharedFrameMagic`，由创建方写入
    quint32 version;                   ///< 固定 `kSharedFrameLayoutVersion`
    quint32 generation;                ///< 代号：与 `wallpaper.open` / `updateSpec` 下发的值一致
    quint32 pixelFormat;               ///< `SharedFramePixelFormat`
    quint32 width;                     ///< 帧宽（像素）
    quint32 height;                    ///< 帧高（像素）
    quint32 stride;                    ///< 每行字节数（= width × 4，不做行对齐）
    quint32 flags;                     ///< 保留，必须为 0
    quint64 slotBytes;                 ///< 单个帧槽字节数（= stride × height）
    std::atomic<quint64> published;    ///< `(sequence << 2) | slot`；0 表示尚无帧
    std::atomic<quint32> readerSlot;   ///< 读者当前持有的槽，`kSharedFrameNoSlot` 表示没有
    std::atomic<quint32> writerAlive;  ///< 写者心跳计数：每发布一帧加一，便于诊断（读者不依赖它）
};

static_assert(std::atomic<quint64>::is_always_lock_free, "共享内存里的 64 位原子量必须无锁");
static_assert(std::atomic<quint32>::is_always_lock_free, "共享内存里的 32 位原子量必须无锁");
static_assert(sizeof(SharedFrameHeader) <= static_cast<std::size_t>(kSharedFrameHeaderBytes),
              "SharedFrameHeader 超出固定头部大小");

/**
 * @brief 从 `published` 取出槽号。
 * @param published 发布字。
 * @return 0..2。
 */
inline constexpr quint32 publishedSlot(quint64 published)
{
    return static_cast<quint32>(published & 0x3U);
}

/**
 * @brief 从 `published` 取出帧序号。
 * @param published 发布字。
 * @return 帧序号；0 表示尚未发布过帧。
 */
inline constexpr quint64 publishedSequence(quint64 published)
{
    return published >> 2;
}

/**
 * @brief 组合发布字。
 * @param sequence 帧序号（从 1 开始递增）。
 * @param slot 槽号 0..2。
 * @return 发布字。
 */
inline constexpr quint64 makePublished(quint64 sequence, quint32 slot)
{
    return (sequence << 2) | (static_cast<quint64>(slot) & 0x3U);
}

/**
 * @brief 计算给定帧尺寸所需的整块映射字节数。
 * @param width 帧宽。
 * @param height 帧高。
 * @return 头部 + 3 个帧槽的总字节数；尺寸为 0 时返回 0。
 */
inline constexpr quint64 sharedFrameMappingBytes(quint32 width, quint32 height)
{
    return (width == 0 || height == 0)
               ? 0
               : static_cast<quint64>(kSharedFrameHeaderBytes) +
                     static_cast<quint64>(kSharedFrameSlotCount) * static_cast<quint64>(width) *
                         static_cast<quint64>(height) * kSharedFrameBytesPerPixel;
}

/// 单帧允许的最大像素数（8K）：两端创建 / 打开映射前都按它拒绝，业务层的上限必须与它相等。
inline constexpr qint64 kSharedFrameMaxPixels = qint64{7680} * qint64{4320};
}  // namespace my_dock::ipc
