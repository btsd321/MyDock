/**
 * @file   BackdropFrameLayer.hpp
 * @brief  窗口内 GPU 背景层的接口：接收宿主的共享纹理环并呈现。
 *
 * @details
 * 壁纸辅助进程把帧写进一组共享纹理（`wallpaper.textureHandles`），之后每帧只发一个环下标
 * （`wallpaper.frameTexture`）。启动台把这两类事件转给实现了本接口的呈现层，由它在窗口里
 * 直接采样共享纹理绘制，不再经过 CPU 像素拷贝。
 *
 * @note 接口不带 Win32 / D3D 类型，句柄以字符串传递（与 IPC 协议同形），实现方自行解析。
 */
#pragma once

#include <QSize>
#include <QStringList>
#include <QtGlobal>

namespace my_dock::ui
{
/**
 * @brief 窗口内 GPU 背景层。
 */
class BackdropFrameLayer
{
public:
    virtual ~BackdropFrameLayer() = default;

    /**
     * @brief 交付一组共享纹理句柄（宿主重建纹理环时下发一次）。
     * @param pixelSize 纹理像素尺寸。
     * @param handles 进程内句柄，十进制或 0x 前缀十六进制字符串。
     * @param generation 纹理环代号；后续帧事件带上同一个代号。
     * @return 纹理已建立返回 true。
     * @note 实现方可以在 GPU 后端尚未就绪时先记下请求，等就绪后再建。
     */
    virtual bool setSharedTextures(const QSize& pixelSize, const QStringList& handles,
                                   qint32 generation) = 0;

    /**
     * @brief 交付一帧：环下标 + 环代号。
     * @param index 环下标。
     * @param generation 环代号；与最近一次 setSharedTextures 不一致时忽略。
     */
    virtual void presentFrame(qint32 index, qint32 generation) = 0;

    /// @brief 丢弃现有纹理（停止播放或更换来源时调用）。
    virtual void clearSharedTextures() = 0;

    /**
     * @brief 当前是否已有可采样的视频纹理。
     * @return 有纹理返回 true。
     * @note 没有纹理时启动台仍要自己画背景（静态壁纸 / 纯色 / 兜底渐变）。
     */
    virtual bool hasVideoTexture() const = 0;
};
}  // namespace my_dock::ui
