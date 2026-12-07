/**
 * @file   FrameBufferPool.hpp
 * @brief  定长帧像素缓冲池：按块大小复用 QImage 的像素内存，避免每帧几十 MB 的分配 / 释放。
 *
 * @details
 * 启动台视频壁纸的帧是固定尺寸的大图（4K 一帧 3840×2160×4 ≈ 33 MB），每帧一次
 * `new` / `delete` 会让系统反复提交与回收几十 MB 页面；池把「释放」变成「归还」，
 * 下一次取同样尺寸的帧直接复用同一块内存。
 *
 * 实现用 Boost.Pool（`boost::pool<>`，BSL-1.0，vcpkg 端口 `boost-pool`，纯头文件）：
 * 按块大小分档，每档一个池；块在 QImage 最后一次 unref 时经 `QImageCleanupFunction`
 * 归还，因此对使用方完全透明 —— 拿到的仍是普通 `QImage`，可以随意拷贝、drawImage、
 * 跨线程传引用计数。
 *
 * @note
 * - 只支持 32 位像素格式（本项目只用到 `Format_ARGB32_Premultiplied`）；其他格式返回空图，
 *   调用方应回退到自己的分配路径。
 * - 同一时刻只保留「当前尺寸」一档：帧尺寸变化时旧档被摘掉，由仍在飞的图像持有并在最后
 *   一次 unref 时释放，不会让每个历史尺寸都常驻两块 4K 像素。
 * - 线程安全：内部用互斥量保护；当前两个使用点（dock 的 GUI 线程、宿主出帧线程）各自独占。
 * - 空闲上限 `maxIdlePerSize`：超过上限时整档 `release_memory()` 归还系统（只回收已经没有块
 *   在用的 chunk），常驻内存有界。
 * - 池对象先于图像销毁也安全：块归属由 QImage 的 cleanup 句柄（内部持共享状态）承载。
 */
#pragma once

#include <QImage>
#include <QSize>
#include <QtGlobal>
#include <memory>

namespace my_dock::ipc
{
/// 每种块大小最多保留的空闲块数：2 块足够覆盖「正在读帧 + 正在绘制」两帧同时在飞。
inline constexpr qint32 kFramePoolMaxIdlePerSize = 2;

/**
 * @brief 定长帧像素缓冲池。
 */
class FrameBufferPool final
{
public:
    /**
     * @brief 构造一个池。
     * @param maxIdlePerSize 每种块大小最多保留的空闲块数（至少 1）。
     */
    explicit FrameBufferPool(qint32 maxIdlePerSize = kFramePoolMaxIdlePerSize);

    /// @brief 析构：只释放池自身；仍被 QImage 持有的块由图像的 cleanup 回调归还。
    ~FrameBufferPool();

    Q_DISABLE_COPY(FrameBufferPool)

    /**
     * @brief 取一块像素缓冲并包装成 QImage。
     * @param size 图像尺寸（非空）。
     * @param format 像素格式；只支持 32 位格式，其他格式返回空图。
     * @return 图像；尺寸无效、格式不支持或内存不足（含池扩容失败）时返回空图。
     * @note 返回的图像不拥有独立初始化的像素：块是复用的，里面是**上一帧的内容**，调用方必须
     *       把每个像素都写一遍。写入用 `scanLine()` / `bits()` 即可，不会深拷贝 —— 刚取出的
     *       图像引用计数为 1，Qt 的 detach 只对共享图像生效。
     */
    QImage acquire(const QSize& size, QImage::Format format);

    /**
     * @brief 当前档位的空闲块数（用例读）。
     * @param size 图像尺寸。
     * @param format 像素格式。
     * @return 该档位空闲块数；当前档位不是这个尺寸时返回 0。
     */
    qsizetype idleCount(const QSize& size, QImage::Format format) const;

    /// @brief 当前档位累计复用次数（用例读）。
    quint64 reuseCount() const;

    /// @brief 当前档位累计新建块次数（用例读）。
    quint64 createCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;  ///< 分档池与统计
};

/**
 * @brief 进程内共享的帧缓冲池。
 * @return 池引用；两个进程（dock / 壁纸宿主）各自持有一份。
 */
FrameBufferPool& sharedFrameBufferPool();
}  // namespace my_dock::ipc
