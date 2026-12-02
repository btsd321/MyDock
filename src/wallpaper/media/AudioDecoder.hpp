/**
 * @file   AudioDecoder.hpp
 * @brief  基于 FFmpeg（avformat + avcodec + swresample，LGPL 动态链接）的循环音频解码器。
 *
 * @details
 * 只在壁纸辅助进程里使用，与 `VideoDecoder` 对称：打开文件 → 选音轨 → 解码 →
 * 用 swresample 重采样成「设备混音格式的 float32 交织采样」→ 交给渲染端。
 * 输出**固定为 float32**：设备可能是 16/32 位整数，换算放在渲染端（只需写一次）。
 *
 * 每次 `nextChunk()` 产出一帧解码结果（通常 1024/2048 个采样，约 20–40ms）：
 * 不做「攒满固定时长」的拼包，避免跨帧边界的部分消费，链路更简单、延迟更低。
 * 播到结尾时先冲干重采样器的滤波延迟，再按 `Options::loop` 回到开头（第一段加 3ms 淡入）。
 *
 * @note
 * - PIMPL：libav* 头文件只出现在实现文件里，对外只暴露 Qt 类型。
 * - 不是线程安全的：一个实例只在一个工作线程里使用。
 * - 播到结尾按 `Options::loop` 回到开头；`rewind()` 供「视频循环时对齐音频」使用。
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <optional>

namespace my_dock::wallpaper::media
{
/**
 * @brief 解码出的一段音频。
 */
struct AudioChunk
{
    /// float32 交织采样（本机字节序）：长度 = frames × options.channels × 4
    QByteArray samples;
    qint32 frames{0};           ///< 帧数（每帧含 channels 个采样）
    qint64 positionMs{0};       ///< 本段起点（毫秒，相对音频起点；每遍从 0 起）
    bool loopRestarted{false};  ///< 本段是否是回到开头后的第一段
};

/**
 * @brief 循环音频解码器。
 */
class AudioDecoder final
{
public:
    /**
     * @brief 打开参数。
     */
    struct Options
    {
        qint32 sampleRate{48000};  ///< 输出采样率（取设备混音格式，必须为正）
        qint32 channels{2};        ///< 输出声道数（取设备混音格式，必须为正）
        bool loop{true};           ///< 播到结尾是否回到开头
    };

    AudioDecoder();
    ~AudioDecoder();
    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;
    AudioDecoder(AudioDecoder&&) noexcept;
    AudioDecoder& operator=(AudioDecoder&&) noexcept;

    /**
     * @brief 打开文件的音频轨。
     * @param path 文件绝对路径。
     * @param options 输出格式与循环策略。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；文件打不开、没有音轨、解码器或重采样初始化失败返回 false。
     * @note 重复调用会先关闭上一个文件。文件没有音轨属于正常情况（很多壁纸本身无声），
     *       调用方据此关掉音频通道并按 `hasAudio=false` 上报。
     */
    bool open(const QString& path, const Options& options, QString* error);

    /// @brief 关闭并释放全部 FFmpeg 资源（析构时自动调用）。
    void close();

    /// @brief 是否已打开。
    bool isOpen() const;

    /**
     * @brief 音频总时长。
     * @return 毫秒；未打开时为 0。
     */
    qint64 durationMs() const;

    /**
     * @brief 从头开始播放（并清空解码器与重采样器的残留）。
     * @note 视频循环时用它把音轨拉回起点，避免两边循环点越差越远。
     */
    void rewind();

    /**
     * @brief 解码下一段。
     * @param error 失败原因，可为 nullptr。
     * @return 一段音频；`loop = false` 且已到结尾，或解码出错时返回 `nullopt`。
     */
    std::optional<AudioChunk> nextChunk(QString* error);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;  ///< FFmpeg 状态
};
}  // namespace my_dock::wallpaper::media
