/**
 * @file   BackdropCompositor.hpp
 * @brief  启动台窗口内的 GPU 背景合成：把辅助进程的共享纹理交给 DirectComposition 呈现。
 *
 * @details
 * 视频帧由辅助进程解码、缩放后写进共享纹理环（`SHARED_NTHANDLE | SHARED_KEYEDMUTEX`），
 * dock 侧用 `OpenSharedResource1` 打开同一块显存，再把它 `CopyResource` 进一张
 * `CreateSwapChainForComposition` 的交换链，挂到 **平台插件交出的 visual** 上由 DWM 合成。
 * 整条链路不经过 CPU，也不存在「窗口被遮挡 → Present 阻塞」的问题。
 *
 * visual 由 `windowsdcomp` 平台插件创建：窗口的 visual 树是「root → [背景 visual（本类挂视频）,
 * UI visual（Qt 绘制的内容）]」，因此视频在图标网格之下、桌面之上。
 *
 * 用法：`attachToVisual(visual, device, compositionDevice)` → `setHandles()`（配合
 * `wallpaper.textureHandles`）→ 每帧 `setFrame(index)`；不透明度用 `setOpacity()`；
 * 关闭时 `detach()`。
 *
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
     * @brief 绑定平台插件交出的 DComp visual 与设备。
     * @param visual `IDCompositionVisual*`：UI visual 之下的背景层。
     * @param d3dDevice `ID3D11Device*`：插件用来建交换链的同一台设备。
     * @param compositionDevice `IDCompositionDevice*`：提交变更要用。
     * @return 三个指针都有效返回 true。
     */
    bool attachToVisual(void* visual, void* d3dDevice, void* compositionDevice);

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
     * @brief 设置视频层整体不透明度（映射到 visual 的 effect group）。
     * @param opacity 0.0~1.0；0 时完全透出桌面。
     */
    void setOpacity(qreal opacity);

    /// @brief 是否已可用（visual 已绑定且交换链建好）。
    bool isReady() const;

    /// @brief 是否已绑定到插件的 DComp visual（detach 后为 false）。
    bool isAttached() const;

    /// @brief 释放交换链、纹理引用与 visual/设备引用。
    void detach();

private:
    struct Impl;
    Impl* m_impl{nullptr};
};
}  // namespace my_dock::ui
