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

class MyDockDcomp
{
public:
    MyDockDcomp();
    ~MyDockDcomp();

    MyDockDcomp(const MyDockDcomp &) = delete;
    MyDockDcomp &operator=(const MyDockDcomp &) = delete;

    // 把整窗位图的 dirtyRect 区域送到屏幕上；targetSize 是该位图的像素尺寸。
    // 返回 false 表示这次没送上去（调用方可以让 Qt 走回退路径）。
    bool present(HWND hwnd, const QImage &image, const QSize &targetSize, const QRect &dirtyRect);

    // 在 UI visual 之下插一个空 visual 给应用方挂视频（返回 IDCompositionVisual*，
    // 失败返回 nullptr）。调用方用 SetContent 挂自己的 composition swapchain。
    void *createBackgroundVisual(HWND hwnd);

    // 这个窗口用的 D3D11 设备（应用方要用同一台设备建 composition swapchain）
    void *d3dDevice(HWND hwnd);

    // 这个窗口用的 IDCompositionDevice：应用方改完 visual 需要自己 Commit
    void *compositionDevice(HWND hwnd);

    void release();

private:
    bool ensureDevice();
    bool ensureComposition(HWND hwnd);
    bool ensureSwapChain(const QSize &size);
    bool ensureStaging(const QSize &size);

    MyDockDcompPrivate *d = nullptr;
};

QT_END_NAMESPACE

#endif // QWINDOWSDCOMP_H
