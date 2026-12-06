/**
 * @file   SharedFrameBuffer.hpp
 * @brief  共享内存帧缓冲的两端：创建方（读者，dock）与打开方（写者，辅助进程）。
 *
 * @details
 * 布局与发布协议见 `SharedFrameLayout.hpp`。本文件只声明 RAII 句柄类：
 * - `SharedFrameReader::create()`：dock 侧创建命名文件映射（安全描述符只允许当前用户），
 *   写好头部，返回读者；析构时关闭映射，辅助进程崩溃也不会泄漏；
 * - `SharedFrameWriter::open()`：辅助进程按名字打开映射并**逐项校验头部**
 *   （magic / version / generation / 尺寸），不符即失败；
 * - 读者 `takeLatest()` 只在有比上次更新的完整帧时返回 QImage（深拷贝，与映射解耦）。
 *
 * @note
 * - Win32 类型只出现在 .cpp；头里只用 Qt 类型与 PIMPL。
 * - 两个类都不可拷贝、可移动；所有方法线程不安全，由各自的单一线程调用。
 */
#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <optional>

namespace my_dock::ipc
{
/**
 * @brief 读者端（dock）：创建并拥有映射。
 */
class SharedFrameReader final
{
public:
    /**
     * @brief 创建一块新的帧缓冲映射。
     * @param mappingName 映射名（调用方生成，含随机令牌，例如 `Local\\my_dock-fb-<hex>`）。
     * @param frameSize 帧像素尺寸，必须非空且不超过调用方的上限。
     * @param generation 代号，写进头部。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回读者；失败返回 `nullopt`。
     */
    static std::optional<SharedFrameReader> create(const QString& mappingName, QSize frameSize,
                                                   quint32 generation, QString* error);

    /**
     * @brief 移动构造。
     * @param other 源对象；移动后不再持有映射，析构时什么也不做。
     */
    SharedFrameReader(SharedFrameReader&& other) noexcept;

    /**
     * @brief 移动赋值。
     * @param other 源对象；本对象原有映射先释放，再接管源对象的映射。
     * @return 本对象。
     */
    SharedFrameReader& operator=(SharedFrameReader&& other) noexcept;
    SharedFrameReader(const SharedFrameReader&) = delete;
    SharedFrameReader& operator=(const SharedFrameReader&) = delete;

    /// @brief 析构：关闭映射视图与句柄（不通知对端）。
    ~SharedFrameReader();

    /// @brief 映射名。
    QString mappingName() const;

    /// @brief 帧像素尺寸。
    QSize frameSize() const;

    /// @brief 代号。
    quint32 generation() const;

    /**
     * @brief 取比上次更新的完整帧。
     * @return 有新帧返回深拷贝的 `Format_ARGB32_Premultiplied` 图像；否则 `nullopt`。
     * @note 头部被写坏（尺寸 / 代号不符）同样返回 `nullopt`，不越界读。
     */
    std::optional<QImage> takeLatest();

private:
    struct Impl;
    /**
     * @brief 接管已建好的内部状态。
     * @param impl 新建的映射状态；所有权转给本对象。
     */
    explicit SharedFrameReader(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;  ///< 映射句柄与视图
};

/**
 * @brief 写者端（辅助进程）：打开 dock 创建的映射并发布帧。
 */
class SharedFrameWriter final
{
public:
    /**
     * @brief 打开已存在的映射。
     * @param mappingName 映射名（来自 `wallpaper.open` 的 surface 参数）。
     * @param expectedSize 期望的帧尺寸。
     * @param expectedGeneration 期望的代号。
     * @param error 失败原因，可为 nullptr。
     * @return 头部校验全部通过返回写者；否则 `nullopt`。
     */
    static std::optional<SharedFrameWriter> open(const QString& mappingName, QSize expectedSize,
                                                 quint32 expectedGeneration, QString* error);

    /**
     * @brief 移动构造。
     * @param other 源对象；移动后不再持有映射，析构时什么也不做。
     */
    SharedFrameWriter(SharedFrameWriter&& other) noexcept;

    /**
     * @brief 移动赋值。
     * @param other 源对象；本对象原有映射先释放，再接管源对象的映射。
     * @return 本对象。
     */
    SharedFrameWriter& operator=(SharedFrameWriter&& other) noexcept;
    SharedFrameWriter(const SharedFrameWriter&) = delete;
    SharedFrameWriter& operator=(const SharedFrameWriter&) = delete;

    /// @brief 析构：关闭映射视图与句柄（不通知对端）。
    ~SharedFrameWriter();

    /// @brief 帧像素尺寸。
    QSize frameSize() const;

    /**
     * @brief 最近一次发布的帧序号。
     * @return 序号；本实例还没发布过帧时返回从映射头继承的值（新建映射为
     * 0，宿主重启接续旧映射时沿用旧序号）。
     * @note 只用于把「发布」事件与共享内存里的帧对上（辅助进程发 `wallpaper.frameReady`
     * 时带上它）； 不要拿它当跨映射的全局水位：帧尺寸 /
     * 模糊变化会重建映射，序号从新映射头重新起算。
     */
    quint64 sequence() const;

    /**
     * @brief 发布一帧。
     * @param frame 帧图像；尺寸必须等于 `frameSize()`，格式不是预乘 ARGB32 时内部转换。
     * @return 发布成功返回 true；尺寸不符返回 false。
     */
    bool publish(const QImage& frame);

private:
    struct Impl;
    /**
     * @brief 接管已校验过头部的内部状态。
     * @param impl 打开的映射状态；所有权转给本对象。
     */
    explicit SharedFrameWriter(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;  ///< 映射句柄、视图与写序号
};
}  // namespace my_dock::ipc
