/**
 * @file   VideoDecoder.hpp
 * @brief  基于 FFmpeg（avformat + avcodec + swscale，LGPL 动态链接）的循环视频解码器。
 *
 * @details
 * 只在壁纸辅助进程里使用。职责：打开文件 → 选第一路视频流 → 解码 → 按目标尺寸以
 * 「等比铺满 + 居中裁切」缩放成 `QImage::Format_ARGB32_Premultiplied` → 播到结尾自动回到开头。
 * 节奏由调用方控制：`nextFrame()` 每调一次出一帧，并给出该帧的显示时长，调用方按它睡眠。
 *
 * @note
 * - PIMPL：libav* 头文件只出现在 `media/` 目录内部的头与实现文件里（`FfmpegHandles.hpp`、
 *   `FfmpegUtils.hpp`、`FrameScaler.hpp` 与本文件的实现），对外只暴露 Qt 类型；
 *   FFmpeg 的句柄全部用带自定义删除器的 `std::unique_ptr` 管理。
 * - 不是线程安全的：一个实例只在一个工作线程里使用。
 * - 硬解（d3d11va）是可选增强：`Options::preferHardware` 为 true 时尝试（默认
 * false），失败静默回退软解。
 */
#pragma once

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
            false};       ///< 是否尝试 d3d11va 硬解（每帧要拷回内存，实测比软解慢，默认关）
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

    /**
     * @brief 修改输出尺寸（下一帧生效）。
     * @param targetSize 新尺寸，必须非空；空尺寸被忽略。
     */
    void setTargetSize(const QSize& targetSize);

    /**
     * @brief 解码下一帧。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回帧；`loop = false` 且已到结尾，或解码出错时返回 `nullopt`。
     */
    std::optional<DecodedFrame> nextFrame(QString* error);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;  ///< FFmpeg 状态
};
}  // namespace my_dock::wallpaper::media
