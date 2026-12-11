/**
 * @file   VideoDecoderImpl.hpp
 * @brief  VideoDecoder 的 FFmpeg 实现状态（解码器、格式上下文、帧与缩放器）。
 *
 * @details
 * 从 `VideoDecoder.cpp` 拆出：`open` 路径与「取帧 / 喂包 / 循环」路径分处两个实现文件，
 * 共享同一个 `Impl` 定义。struct 定义只放在这里，避免两处各写一份而漂移。
 *
 * @note 只有 media/ 内部的实现文件包含 libav* 头；本头也不例外，不要把它带进其它模块。
 */
#pragma once

#include <QByteArray>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QThread>
#include <algorithm>

#include "wallpaper/common/media/D3d11FrameScaler.hpp"
#include "wallpaper/common/media/FfmpegHandles.hpp"
#include "wallpaper/common/media/FfmpegUtils.hpp"
#include "wallpaper/common/media/FrameScaler.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"
#include "wallpaper/media/VideoDecoder.hpp"

// D3D11 头必须先在 C++ 链接下引入，FFmpeg 的 C 头再放进 extern "C"：
// hwcontext_d3d11va.h 会包含 d3d11.h，顺序反过来会让 d3d11.h 落进 C 链接里（运算符无法重载）
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

extern "C"
{
#include <libavutil/dict.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/log.h>
#include <libavutil/mathematics.h>
}

#include "wallpaper/media/VideoDecoderSupport.hpp"

namespace my_dock::wallpaper::media
{
Q_DECLARE_LOGGING_CATEGORY(lcVideoDecoder)

struct VideoDecoder::Impl
{
    /// @brief 取帧结果。
    enum class Fetch : qint32
    {
        Frame,  ///< `decoded` 里有一帧
        End,    ///< 不循环且已到结尾
        Failed  ///< 出错，原因已写入 error
    };

    /// @brief 取图结果。
    enum class Take : qint32
    {
        Frame,     ///< 成功，`out` 里有一帧图像
        NotReady,  ///< 回读还没完成（不阻塞）：这一帧已提交给 GPU，本拍不出图；它的时间信息先记下，
                   ///< 下一拍读到图时再配回去
        Retry,     ///< 缩放失败已重开为软解：这一帧丢了，调用方可以再推进一次
        Fail       ///< 出错（或当前没有待取帧），原因已写入 error
    };

    Options options;                      ///< 打开参数（targetSize 随 setTargetSize 更新）
    QString path;                         ///< 当前文件路径，硬解回传失败改用软解时重新打开
    detail::FormatContextPtr format;      ///< 封装上下文
    detail::CodecContextPtr codec;        ///< 解码器上下文
    detail::BufferRefPtr hardwareDevice;  ///< D3D11VA 设备上下文（软解时为空）
    detail::PacketPtr packet;             ///< 复用的数据包
    detail::FramePtr decoded;             ///< 解码输出，硬解时是 GPU 帧
    detail::D3d11FrameScaler gpuScaler;   ///< 硬解帧的 GPU 缩放与回读
    detail::FrameScaler scaler;           ///< 软解帧的 cover 裁切与缩放
    qint32 streamIndex{-1};               ///< 视频流下标
    AVRational timeBase{0, 1};            ///< 视频流时间基
    qint64 startTimestamp{0};             ///< 视频流起点时间戳（流时间基单位）
    QSize sourceSize;                     ///< 源视频像素尺寸
    qint64 averageFrameMs{detail::kFallbackFrameDurationMs};  ///< 按平均帧率推导的帧间隔
    bool hardwareActive{false};                               ///< 解码器是否挂了 D3D11VA 设备
    bool inputDrained{false};                                 ///< 已向解码器送入冲刷空包
    bool finished{false};                                     ///< 不循环模式已播完
    bool restartPending{false};                               ///< 下一帧是回到开头后的第一帧
    qint64 framesThisPass{0};                                 ///< 当前这一遍取出的帧数
    qint64 lastTimestampMs{-1};                               ///< 当前这一遍上一帧的时间戳（毫秒）
    bool pendingFrame{false};  ///< decoded 里是否有一帧已解码、待取图
    /// 上一拍提交给缩放器那一帧的时间信息（非阻塞回读晚一拍出图，元数据要跟着图走）
    DecodedFrame submittedFrame;
    bool hasSubmittedFrame{false};
    qint64 pendingDurationMs{0};       ///< 待取帧的显示时长（毫秒）
    qint64 pendingTimestampMs{0};      ///< 待取帧的时间戳（毫秒）
    bool pendingLoopRestarted{false};  ///< 待取帧是否是回到开头后的第一帧

    bool openFile(const QString& filePath, bool useHardware, QString* error);
    bool openInput(const QString& filePath, QString* error);
    bool selectStream(QString* error);
    bool openCodec(const AVStream& stream, bool useHardware, QString* error);
    bool createCodec(const AVStream& stream, const AVCodec& decoder, bool hardware, QString* error);
    void release();
    Fetch fetchFrame(QString* error);
    bool feedPacket(qint32* decodeErrors, QString* error);
    bool restartStream(QString* error);
    void stampFrame(const AVFrame& frame);
    bool advanceFrame(QString* error);
    /**
     * @brief 把待取帧缩放并回读成图像。
     * @param out 成功时写入输出帧（图像 + 时间信息）。
     * @param blocking true：同步等到这一帧的图（同步取帧接口用）；false：非阻塞，晚一拍出图。
     * @param error 失败原因，可为 nullptr。
     * @param presentTarget 非空时把缩放结果直接写进这块纹理（硬解路径），不回读。
     * @return 取图结果。
     */
    Take takePendingImage(DecodedFrame* out, bool blocking, QString* error,
                          ID3D11Texture2D* presentTarget = nullptr);
    std::optional<DecodedFrame> pull(QString* error);
};

/**
 * @brief 打开文件：校验、建封装与解码器、分配复用的包与帧。
 * @param filePath 文件路径。
 * @param useHardware 是否尝试 D3D11VA。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；失败时全部资源已释放。
 */
}  // namespace my_dock::wallpaper::media
