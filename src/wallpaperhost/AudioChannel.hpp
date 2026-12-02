/**
 * @file   AudioChannel.hpp
 * @brief  壁纸音轨通道：把 `media::AudioDecoder` 与 `win::AudioRender` 接成一条可暂停的流水线。
 *
 * @details
 * 运行在自己的线程里，职责只有三件：
 * 1. 打开默认渲染设备 → 用设备的混音格式（采样率 / 声道）打开解码器，两者格式天然对齐；
 * 2. 按待播缓冲水位从解码器取段、推给渲染端：低于水位就解码，够了就等，不忙等；
 * 3. 暂停时停止推送（渲染端输出静音），恢复后接着放；关闭时停线程并释放设备。
 *
 * 设备切换 / 拔出：渲染端检测到 `AUDCLNT_E_DEVICE_INVALIDATED` 会结束自身线程，本类发现
 * 渲染端不再活跃后按 1 秒退避重建「设备 + 解码器」（解码器必须按新格式重开，位置会回到开头，
 * 这是可接受的降级：壁纸音轨没有精确对齐要求）。
 *
 * @note
 * - 失败一律静默降级：没有音轨、没有音频设备、解码出错都只记日志并让 `isActive()` 为 false，
 *   出帧链路完全不受影响。
 * - 阻塞边界：`start()` 等初始化结果的时长上限是 `kAudioChannelStartTimeoutMs`，失败路径上
 *   还会再等一次线程退出（最多 `kAudioChannelStopTimeoutMs`）；`stop()` 同样最多等
 *   `kAudioChannelStopTimeoutMs`。其余方法（`isActive()` / `setVolume()` / `setPaused()` /
 *   `underrunFrames()`）不阻塞。公开方法可在任意线程调用。
 * - 线程一旦在超时内没退出（卡在驱动调用里），本类放弃那份实现：状态不清空、不再复用，
 *   下一次 `start()` 换一份全新的实现，卡住的线程随它持有的共享状态一起结束。
 */
#pragma once

#include <QMutex>
#include <QString>
#include <QtGlobal>
#include <memory>

namespace my_dock::wallpaperhost
{
/// `start()` 等待初始化的上限（毫秒）：设备打开 + 解码器打开，正常几十毫秒。
inline constexpr qint32 kAudioChannelStartTimeoutMs = 3000;

/// 等待音频线程退出的上限（毫秒）：超时只告警，不析构仍在运行的线程。
inline constexpr qint32 kAudioChannelStopTimeoutMs = 3000;

/**
 * @brief 壁纸音轨通道。
 */
class AudioChannel final
{
public:
    AudioChannel();

    /// @brief 停止并释放（析构时自动调用）。
    ~AudioChannel();

    Q_DISABLE_COPY(AudioChannel)

    /**
     * @brief 打开音轨并开始播放。
     * @param path 媒体文件绝对路径（视频壁纸就是视频文件本身）。
     * @param volumePercent 音量 0..100（越界夹取）。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；文件没有音轨、没有可用音频设备、解码器打不开返回 false。
     * @note 已在运行时先停止再打开（换壁纸就是走这条路）。
     */
    bool start(const QString& path, qint32 volumePercent, QString* error);

    /**
     * @brief 停止播放并释放设备；可重复调用。
     * @note 最多等 `kAudioChannelStopTimeoutMs`；超时则放弃当前实现（见类说明）。
     */
    void stop();

    /**
     * @brief 是否正在出声。
     * @return 线程存活且渲染端活跃返回 true；设备被拔出 / 重开中会短暂为 false。
     */
    bool isActive() const;

    /**
     * @brief 设置音量。
     * @param volumePercent 0..100（越界夹取），运行中即时生效。
     */
    void setVolume(qint32 volumePercent);

    /**
     * @brief 暂停 / 恢复。
     * @param paused true 暂停（渲染端继续输出静音，设备保持打开，恢复无延迟）。
     */
    void setPaused(bool paused);

    /**
     * @brief 累计欠载补静音的帧数（诊断用）。
     * @return 帧数；未启动时为 0。
     */
    qint64 underrunFrames() const;

private:
    struct Impl;

    /**
     * @brief 换一份全新的实现（卡住的线程仍然持有旧实现，由它自己释放）。
     * @note 调用方必须持有 `m_mutex`。
     */
    void replaceImpl();

    mutable QMutex m_mutex;        ///< 串行化 start() / stop() 与实现指针替换
    std::shared_ptr<Impl> m_impl;  ///< 线程、解码器与渲染端
};
}  // namespace my_dock::wallpaperhost
