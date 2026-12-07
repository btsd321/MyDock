/**
 * @file   BackdropWindow.hpp
 * @brief  辅助进程持有的独立背景窗口：用 flip-model swapchain 直接呈现视频帧。
 *
 * @details
 * 窗口是「壁纸层」：铺满启动台所在显示器的物理像素矩形、位于 z 序底部（不置顶）、
 * 不激活、不进 Alt-Tab、鼠标穿透。启动台是半透明分层窗口，背景画面从它下面透出来，
 * 因此视频帧不再需要回读到共享内存、也不需要 dock 逐帧上传整屏位图。
 *
 * swapchain 的尺寸是**降采样后的帧尺寸**（`backdropFrameSize()`），由 DWM 放大到窗口尺寸：
 * 模糊的观感与「按降采样尺寸出帧、GUI 侧平滑放大」等价，而 GPU 只需要处理小纹理。
 *
 * @note 只依赖 QtCore 与 D3D11/DXGI；窗口与 swapchain 都由创建它的线程使用。
 * @note 呈现必须按目标帧率排拍（例如 60fps = 每个 vsync 一次、30fps = 每 4 个 vsync 一次）：
 *       连续不限频 present 在被遮挡时会被 DXGI 限流到 1Hz。
 */
#pragma once

#include <QSize>
#include <QtGlobal>

struct ID3D11Device;
struct ID3D11Texture2D;

namespace my_dock::wallpaperhost
{
/**
 * @brief 独立的背景窗口与它的 flip-model swapchain。
 */
class BackdropWindow
{
public:
    BackdropWindow();
    ~BackdropWindow();

    BackdropWindow(const BackdropWindow&) = delete;
    BackdropWindow& operator=(const BackdropWindow&) = delete;

    /**
     * @brief 创建窗口（不创建 swapchain）。
     * @param pixelSize 窗口覆盖的物理像素尺寸（通常等于显示器分辨率）。
     * @return 创建成功返回 true；重复调用返回当前状态。
     */
    bool create(const QSize& pixelSize);

    /**
     * @brief 按帧尺寸准备 swapchain（尺寸变化时重建）。
     * @param device 解码器所在的 D3D11 设备。
     * @param frameSize 帧像素尺寸（降采样后的尺寸，由 DWM 放大到窗口）。
     * @return 可用返回 true；设备为空或创建失败返回 false。
     */
    bool ensureSurface(ID3D11Device* device, const QSize& frameSize);

    /// @brief 当前 swapchain 需要的帧尺寸；未创建时为空。
    QSize frameSize() const;

    /// @brief swapchain 第 0 号缓冲（视频处理器直接画到这里）；未创建时为空。
    ID3D11Texture2D* backBuffer() const;

    /**
     * @brief 把当前 back buffer 呈现到屏幕。
     * @return 呈现成功返回 true；失败后 `isBroken()` 为 true，调用方应回退像素路径。
     * @note 阻塞到下一个 vsync（sync interval 1），调用方按目标帧率排拍即可。
     */
    bool present();

    /// @brief 是否已经因为设备丢失 / 呈现失败而不可用。
    bool isBroken() const;

    /// @brief 显示窗口并压到 z 序底部（不抢焦点、不置顶）。
    void show();

    /// @brief 隐藏窗口（保持 swapchain，便于下次快速显示）。
    void hide();

    /// @brief 窗口当前是否可见。
    bool isVisible() const;

    /**
     * @brief 处理该窗口线程上的待处理消息。
     * @note 窗口由调用线程创建，必须由它泵消息，否则系统广播消息会阻塞发送方。
     */
    void pumpMessages();

    /// @brief 释放窗口与 swapchain。
    void destroy();

private:
    struct Impl;
    Impl* m_impl{nullptr};
};
}  // namespace my_dock::wallpaperhost
