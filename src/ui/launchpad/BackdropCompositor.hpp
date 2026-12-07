/**
 * @file   BackdropCompositor.hpp
 * @brief  启动台窗口内的 GPU 背景合成：把辅助进程的共享纹理交给 DirectComposition 呈现。
 *
 * @details
 * 视频帧由辅助进程解码、缩放后写进共享纹理环（`SHARED_NTHANDLE | SHARED_KEYEDMUTEX`），
 * dock 侧用 `OpenSharedResource1` 打开同一块显存，再把它 `CopyResource` 进一张
 * `CreateSwapChainForComposition` 的交换链，挂到 DirectComposition visual 上由 DWM 合成。
 * 整条链路不经过 CPU，也不存在「窗口被遮挡 → Present 阻塞」的问题。
 *
 * 用法：`attach(hwnd)` → `setHandles()`（配合 `wallpaper.textureHandles`）→ 每帧
 * `setFrame(index)`；不透明度用 `setOpacity()`；关闭时 `detach()`。
 *
 * @note 只有 Windows 且窗口带 `WS_EX_NOREDIRECTIONBITMAP` 时 visual 才能与 Qt 绘制的内容共存。
 * @note 任一步失败都返回 false，调用方应回退到 QPainter + 分层窗口的像素路径。
 */
#pragma once

#include <QSize>
#include <QStringList>
#include <QtGlobal>

namespace my_dock::ui
{
/**
 * @brief 启动台窗口内的背景合成器。
 */
class BackdropCompositor
{
public:
    BackdropCompositor();
    ~BackdropCompositor();

    BackdropCompositor(const BackdropCompositor&) = delete;
    BackdropCompositor& operator=(const BackdropCompositor&) = delete;

    /**
     * @brief 在窗口上建立合成目标。
     * @param hwnd 启动台窗口句柄。
     * @return 成功返回 true；无 D3D11 / DComp 时返回 false。
     */
    bool attach(void* hwnd);

    /**
     * @brief 打开辅助进程交付的共享纹理。
     * @param frameSize 帧像素尺寸。
     * @param handles 目标进程内有效的句柄（字符串形式，十进制或 0x 前缀）。
     * @return 至少打开一张并建好交换链返回 true。
     */
    bool setHandles(const QSize& frameSize, const QStringList& handles);

    /**
     * @brief 呈现环里的某一帧。
     * @param index 环下标。
     * @return 成功提交返回 true；下标无效或纹理未打开返回 false。
     */
    bool setFrame(qint32 index);

    /**
     * @brief 用纯色填满 visual（用于验证 visual 与 Qt 绘制内容的层序）。
     * @param size 交换链尺寸。
     * @param red/green/blue 颜色分量 0~255。
     * @return 成功返回 true。
     */
    bool showSolid(const QSize& size, qint32 red, qint32 green, qint32 blue);

    /**
     * @brief 设置整体不透明度。
     * @param opacity 0.0~1.0。
     */
    void setOpacity(qreal opacity);

    /// @brief 是否已可用（attach 与 setHandles 都成功）。
    bool isReady() const;

    /// @brief 释放合成目标、交换链与纹理引用。
    void detach();

private:
    struct Impl;
    Impl* m_impl{nullptr};
};
}  // namespace my_dock::ui
