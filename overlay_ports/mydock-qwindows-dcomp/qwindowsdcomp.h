// Copyright (C) 2026 my_dock contributors.
// SPDX-License-Identifier: LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
//
// my_dock fork 增加：用 DirectComposition 承载 Qt 的 raster 内容。
//
// 背景：Qt 的透明窗口在 Windows 上走 UpdateLayeredWindowIndirect（CPU 位图 → DWM），
// 4K 全屏每帧要拷整窗位图。这里改成把 backing store 的位图上传进一张 DYNAMIC 纹理，
// 用 flip-model composition swapchain + 预乘 alpha 交给 DWM 在 GPU 上合成。
// 窗口本身必须带 WS_EX_NOREDIRECTIONBITMAP（没有 redirection surface），否则 DWM 会用
// 窗口自己的表面盖住 visual —— 见 qwindowswindow.cpp 里的窗口创建分支。
//
// visual 树形如：root（无内容）→ [背景 visual（可选，应用方挂视频）, UI visual（Qt 内容）]

#ifndef QWINDOWSDCOMP_H
#define QWINDOWSDCOMP_H

#include <QtCore/qsize.h>
#include <QtGui/qimage.h>

QT_BEGIN_NAMESPACE

struct MyDockDcompPrivate;

/**
 * @brief 一个顶层窗口的 DirectComposition 承载：Qt 内容 + 应用方视频层。
 */
class MyDockDcomp
{
public:
    /**
     * @brief 构造承载对象：只建私有状态，D3D 设备等第一次用到窗口时才创建。
     */
    MyDockDcomp();

    /**
     * @brief 析构：释放全部 COM 对象与 D3D 设备。
     */
    ~MyDockDcomp();

    MyDockDcomp(const MyDockDcomp&) = delete;
    MyDockDcomp& operator=(const MyDockDcomp&) = delete;

    /**
     * @brief 把整窗位图的 dirtyRect 区域送到屏幕上。
     * @param hwnd 目标窗口（带 WS_EX_NOREDIRECTIONBITMAP）。
     * @param image backing store 位图；ARGB32_Premultiplied 时零转换。
     * @param targetSize 位图的像素尺寸，swapchain 与纹理都按它创建。
     * @param dirtyRect 需要更新的区域（窗口坐标）；无效时按整幅 targetSize 处理。
     * @return 这一帧已提交返回 true；失败返回 false，调用方可以让 Qt 走回退路径。
     * @note 非预乘格式在拷贝时逐行换算，只有少见格式才整图转换。
     */
    bool present(HWND hwnd, const QImage& image, const QSize& targetSize, const QRect& dirtyRect);

    /**
     * @brief 在 UI visual 之下插一个空 visual，给应用方挂视频层。
     * @param hwnd 目标窗口。
     * @return 新增 visual 的 `IDCompositionVisual*`（已 AddRef，调用方负责 Release）；
     *         失败返回 nullptr。
     * @note 返回裸指针是 COM 语义。调用方用 SetContent 挂自己的 composition swapchain。
     */
    void* createBackgroundVisual(HWND hwnd);

    /**
     * @brief 取这个窗口使用的 D3D11 设备。
     * @param hwnd 目标窗口。
     * @return `ID3D11Device*`（生命周期归本对象）；失败返回 nullptr。
     * @note 应用方要用同一台设备建 composition swapchain，否则挂不到 visual 上。
     */
    void* d3dDevice(HWND hwnd);

    /**
     * @brief 取这个窗口使用的 IDCompositionDevice。
     * @param hwnd 目标窗口。
     * @return `IDCompositionDevice*`（生命周期归本对象）；失败返回 nullptr。
     * @note 应用方改完 visual 需要自己调用 Commit。
     */
    void* compositionDevice(HWND hwnd);

    /**
     * @brief 释放与窗口、设备相关的全部资源。
     * @note 释放后同一个对象可以绑定新窗口，D3D 设备会重新创建。
     */
    void release();

private:
    /**
     * @brief 确保 D3D11 设备与上下文就绪。
     * @return 设备可用返回 true。
     */
    bool ensureDevice();

    /**
     * @brief 确保窗口的 DComp target 与 visual 树就绪。
     * @param hwnd 目标窗口。
     * @return 绑定成功返回 true。
     */
    bool ensureComposition(HWND hwnd);

    /**
     * @brief 确保与尺寸匹配的 composition swapchain。
     * @param size 目标像素尺寸。
     * @return 可用返回 true。
     */
    bool ensureSwapChain(const QSize& size);

    /**
     * @brief 确保与尺寸匹配的 staging 与全帧累积纹理。
     * @param size 目标像素尺寸。
     * @return 两张纹理都可用且累积纹理已清零返回 true。
     */
    bool ensureStaging(const QSize& size);

    MyDockDcompPrivate* d = nullptr;
};

QT_END_NAMESPACE

#endif  // QWINDOWSDCOMP_H
