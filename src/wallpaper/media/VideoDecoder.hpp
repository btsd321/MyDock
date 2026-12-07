/**
 * @file   VideoDecoder.hpp
 * @brief  基于 FFmpeg（avformat + avcodec + swscale，LGPL 动态链接）的循环视频解码器。
 *
 * @details
 * 只在壁纸辅助进程里使用。职责：打开文件 → 选第一路视频流 → 解码 → 按目标尺寸以
 * 「等比铺满 + 居中裁切」缩放成 `QImage::Format_ARGB32_Premultiplied` → 播到结尾自动回到开头。
 *
 * 节奏由调用方控制，分两种用法：
 * - `advance()` + `takePending()`：按墙钟跳帧时用。`advance()` 只解码并记下这帧的时间信息
 *   （实测 4K60 约 0.24 ms/帧），`takePending()` 只把这一帧缩放 + 回读成图像；被跳过的帧
 *   不必付出回读代价。壁纸宿主走这条路径。
 * - `nextFrame()`：一次要一帧的便捷封装（内部就是上面两步），保留给简单调用方与用例。
 *
 * @note
 * - PIMPL：libav* 头文件只出现在 `media/` 目录内部的头与实现文件里（`FfmpegHandles.hpp`、
 *   `FfmpegUtils.hpp`、`FrameScaler.hpp` 与本文件的实现），对外只暴露 Qt 类型；
 *   FFmpeg 的句柄全部用带自定义删除器的 `std::unique_ptr` 管理。
 * - 不是线程安全的：一个实例只在一个工作线程里使用。
 * - 硬解（d3d11va）默认开启：硬解帧交给 `D3d11FrameScaler` 在 GPU 上缩放后只回读目标
 * 尺寸的小帧，大分辨率源比软解便宜。设备、视频处理器不可用或缩放出错时重开为软解，
 * 软解线程数按源分辨率与逻辑核数给（见 `softwareDecodeThreads()`）。
 */
#pragma once

struct ID3D11Device;
struct ID3D11Texture2D;

#include <QImage>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <optional>

namespace my_dock::wallpaper::media
{
/**
 * @brief 解码出的一帧。
 * @note `durationMs` 依次取帧自带的时长、与上一帧的时间戳差、平均帧率，并钳制到至少 1 毫秒。
 */
struct DecodedFrame
{
    QImage image;               ///< 已缩放到目标尺寸的帧（ARGB32 预乘）
    qint64 durationMs{33};      ///< 本帧应显示的时长（毫秒），至少 1
    bool loopRestarted{false};  ///< 本帧是否是回到开头后的第一帧
    qint64 timestampMs{0};      ///< 本帧时间戳（毫秒，相对视频起点；每遍从 0 起，同一遍内递增）
};

/**
 * @brief 软件解码线程数：按源分辨率与逻辑核数决定。
 * @param sourceSize 源视频像素尺寸。
 * @return 4K 及以上取 `min(核数/2, 8)`、至少 4；1080p 及以上取 `min(核数/4, 4)`、
 *         至少 2；更小的源固定 2。
 * @note 实测 4K H.264 用 2 线程解码要 15 ms/帧、8 线程只要 4.5 ms；线程再多只会跟
 *       dock 与壁纸本体抢核心，因此按分辨率封顶而不是用满核心。
 */
qint32 softwareDecodeThreads(const QSize& sourceSize);

/**
 * @brief 循环视频解码器。
 */
class VideoDecoder final
{
public:
    /**
     * @brief 打开参数。
     */
    struct Options
    {
        QSize targetSize;  ///< 输出尺寸（像素），必须非空
        bool preferHardware{
            true};        ///< 是否尝试 d3d11va 硬解（失败、或 GPU 缩放不可用时自动回退软解）
        bool loop{true};  ///< 播到结尾是否回到开头
    };

    VideoDecoder();
    ~VideoDecoder();
    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;
    VideoDecoder(VideoDecoder&&) noexcept;
    VideoDecoder& operator=(VideoDecoder&&) noexcept;

    /**
     * @brief 打开视频文件。
     * @param path 文件绝对路径。
     * @param options 打开参数。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；重复调用会先关闭上一个文件。
     */
    bool open(const QString& path, const Options& options, QString* error);

    /// @brief 关闭并释放全部 FFmpeg 资源（析构时自动调用）。
    void close();

    /// @brief 是否已打开。
    bool isOpen() const;

    /// @brief 源视频的原始像素尺寸（打开成功后有效）。
    QSize sourceSize() const;

    /// @brief 当前是否走 D3D11 硬解（软解回退、或设备不可用时为 false）。
    bool hardwareActive() const;

    /**
     * @brief 修改输出尺寸（下一帧生效）。
     * @param targetSize 新尺寸，必须非空；空尺寸被忽略。
     */
    void setTargetSize(const QSize& targetSize);

    /**
     * @brief 解码下一帧。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回帧；`loop = false` 且已到结尾，或解码出错时返回 `nullopt`。
     * @note 等价于 `advance()` + `takePending()`；「按墙钟跳帧」的调用方应当直接用这两个，
     *       以免为将被丢弃的帧付出缩放与回读的代价。
     */
    std::optional<DecodedFrame> nextFrame(QString* error);

    /**
     * @brief 只解码推进到下一帧：更新待取帧的时间戳与时长，不做缩放与回读。
     * @param error 失败原因，可为 nullptr。
     * @return 取到一帧返回 true；`loop = false` 且已到结尾，或解码出错时返回 false。
     * @note 再次调用会丢掉上一帧尚未取走的画面（这正是「按墙钟跳帧」需要的行为）；
     *       解码本身很便宜（4K60 实测约 0.24 ms/帧），代价全在 `takePending()`。
     */
    bool advance(QString* error);

    /**
     * @brief 把 `advance()` 解出的那一帧缩放并回读成图像。
     * @param error 失败原因，可为 nullptr。
     * @return 帧（图像 + 时间戳 / 时长 / 循环标记）；没有待取帧或取图失败返回 `nullopt`。
     * @note 硬解的视频处理器不可用时会重开一次软解并丢弃当前帧：此时返回 `nullopt` 且
     *       `error` 为空，下一次 `advance()` 会走软解。**重开是重新打开文件**，播放位置随之
     *       回到视频开头（与硬解退回软解时一致），调用方无需特殊处理，但要知道会有一次跳回。
     */
    std::optional<DecodedFrame> takePending(QString* error);

    /**
     * @brief 当前硬解路径使用的 D3D11 设备。
     * @return 设备指针；软解、未打开或没有 hwdevice 时返回 nullptr。
     * @note 画面要写进共享纹理时必须用同一块设备，否则纹理不能共用。
     * @note 指针由 hwdevice 上下文持有，只在解码器打开期间有效；不要缓存到打开之外。这里取的是
     *       上下文里的那份（不是缩放器缓存的），解码器重开后不会悬空。
     */
    ID3D11Device* hardwareDevice() const;

    /// @brief 取硬解设备锁（与解码器共用同一把，避免与其并发访问互等）。
    void lockDevice();

    /// @brief 释放硬解设备锁。
    void unlockDevice();

    /**
     * @brief 取这一帧，并把缩放结果直接写进调用方纹理（不回读）。
     * @param presentTarget 目标纹理（共享纹理环里的一张代理）；为空时等同 `takePending()`。
     * @param error 失败原因，可为 nullptr。
     * @return 取到帧返回结果（`image` 为空，画面已在纹理里）；没有可取的帧返回 `nullopt`。
     * @note 只在硬解路径可用：软解时返回 `nullopt` 并写 error，调用方退回像素路径。
     * @note 目标纹理的格式 / mip / array / sample 与输出不一致时这一帧跳过（返回 `nullopt`、
     *       `error` 为空）；尺寸不同但格式一致时只拷交集区域。
     */
    std::optional<DecodedFrame> takePendingInto(ID3D11Texture2D* presentTarget, QString* error);

    /// @brief 待取帧的显示时长（毫秒）；没有待取帧时返回 0。
    qint64 pendingDurationMs() const;

    /// @brief 是否有已解码、尚未取图的一帧。
    bool hasPendingFrame() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;  ///< FFmpeg 状态
};
}  // namespace my_dock::wallpaper::media
