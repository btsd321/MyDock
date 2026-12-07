// Copyright (C) 2026 my_dock contributors.
// SPDX-License-Identifier: LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
//
// my_dock fork 增加：DirectComposition 承载 Qt raster 内容的实现。

#include <dcomp.h>

#include <QtCore/qloggingcategory.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "qwindowsdcomp.h"

QT_BEGIN_NAMESPACE

using Microsoft::WRL::ComPtr;

Q_DECLARE_LOGGING_CATEGORY(lcQpaDcomp)
Q_LOGGING_CATEGORY(lcQpaDcomp, "qt.qpa.windows.dcomp")

struct MyDockDcompPrivate
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDCompositionDevice> dcomp;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> root;      // 容器：本身没有内容
    ComPtr<IDCompositionVisual> uiVisual;  // Qt 内容（backing store 的位图）
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID3D11Texture2D> backBuffer;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<ID3D11Texture2D> frameBuffer;  ///< 全帧累积：flip 交换链的后缓冲轮换，必须整帧拷入
    HWND hwnd = nullptr;
    QSize size;
    QSize textureSize;

    void resetTarget()
    {
        backBuffer.Reset();
        swapChain.Reset();
        uiVisual.Reset();
        root.Reset();
        target.Reset();
        dcomp.Reset();
        staging.Reset();
        hwnd = nullptr;
        size = QSize();
    }
};

MyDockDcomp::MyDockDcomp() : d(new MyDockDcompPrivate)
{
}

MyDockDcomp::~MyDockDcomp()
{
    release();
    delete d;
    d = nullptr;
}

void MyDockDcomp::release()
{
    if (d == nullptr)
        return;
    d->resetTarget();
    d->context.Reset();
    d->device.Reset();
}

bool MyDockDcomp::ensureDevice()
{
    if (d->device)
        return true;
    // BGRA 支持必须开：composition swapchain 的格式是 B8G8R8A8_UNORM
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr =
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                          ARRAYSIZE(levels), D3D11_SDK_VERSION, &d->device, &level, &d->context);
    if (FAILED(hr))
    {
        qCWarning(lcQpaDcomp) << "D3D11CreateDevice failed" << Qt::hex << hr;
        return false;
    }
    return true;
}

bool MyDockDcomp::ensureComposition(HWND hwnd)
{
    if (d->root && d->hwnd == hwnd)
        return true;
    d->resetTarget();
    if (!ensureDevice())
        return false;
    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(d->device.As(&dxgiDevice)))
        return false;
    HRESULT hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&d->dcomp));
    if (FAILED(hr))
    {
        qCWarning(lcQpaDcomp) << "DCompositionCreateDevice failed" << Qt::hex << hr;
        return false;
    }
    // topmost=TRUE：这个窗口没有 redirection surface，visual 树就是窗口的全部内容
    hr = d->dcomp->CreateTargetForHwnd(hwnd, TRUE, &d->target);
    if (FAILED(hr))
    {
        qCWarning(lcQpaDcomp) << "CreateTargetForHwnd failed" << Qt::hex << hr;
        d->resetTarget();
        return false;
    }
    if (FAILED(d->dcomp->CreateVisual(&d->root)) || FAILED(d->dcomp->CreateVisual(&d->uiVisual)) ||
        FAILED(d->target->SetRoot(d->root.Get())))
    {
        qCWarning(lcQpaDcomp) << "DComp visual setup failed";
        d->resetTarget();
        return false;
    }
    // 只有一个子 visual 时顺序无关；insertAbove 与 referenceVisual 传 NULL 的组合语义不明确，
    // 统一用「插到末尾」
    if (FAILED(d->root->AddVisual(d->uiVisual.Get(), FALSE, nullptr)))
    {
        qCWarning(lcQpaDcomp) << "AddVisual(ui) failed";
        d->resetTarget();
        return false;
    }
    d->hwnd = hwnd;
    return true;
}

void* MyDockDcomp::createBackgroundVisual(HWND hwnd)
{
    if (hwnd == nullptr || !ensureComposition(hwnd))
        return nullptr;
    ComPtr<IDCompositionVisual> background;
    if (FAILED(d->dcomp->CreateVisual(&background)))
        return nullptr;
    // insertBelow = uiVisual：应用方的视频层在 Qt 内容之下、桌面之上
    if (FAILED(d->root->AddVisual(background.Get(), FALSE, d->uiVisual.Get())))
        return nullptr;
    d->dcomp->Commit();
    // 交给调用方：AddRef 后返回裸指针（COM 语义）
    IDCompositionVisual* raw = background.Get();
    raw->AddRef();
    return raw;
}

void* MyDockDcomp::d3dDevice(HWND hwnd)
{
    if (hwnd == nullptr || !ensureComposition(hwnd))
        return nullptr;
    return d->device.Get();
}

void* MyDockDcomp::compositionDevice(HWND hwnd)
{
    if (hwnd == nullptr || !ensureComposition(hwnd))
        return nullptr;
    return d->dcomp.Get();
}

bool MyDockDcomp::ensureSwapChain(const QSize& size)
{
    if (d->swapChain && d->size == size)
        return true;
    if (!d->dcomp)
        return false;
    // 尺寸变化：重建 composition swapchain（预乘 alpha，两张缓冲）
    d->backBuffer.Reset();
    d->swapChain.Reset();
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(d->device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
    {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = static_cast<UINT>(size.width());
    desc.Height = static_cast<UINT>(size.height());
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Scaling = DXGI_SCALING_STRETCH;
    HRESULT hr =
        factory->CreateSwapChainForComposition(d->device.Get(), &desc, nullptr, &d->swapChain);
    if (FAILED(hr))
    {
        qCWarning(lcQpaDcomp) << "CreateSwapChainForComposition failed" << Qt::hex << hr;
        d->swapChain.Reset();
        return false;
    }
    if (FAILED(d->swapChain->GetBuffer(0, IID_PPV_ARGS(&d->backBuffer))) ||
        FAILED(d->uiVisual->SetContent(d->swapChain.Get())))
    {
        qCWarning(lcQpaDcomp) << "composition swapchain setup failed";
        d->backBuffer.Reset();
        d->swapChain.Reset();
        return false;
    }
    d->size = size;
    return true;
}

bool MyDockDcomp::ensureStaging(const QSize& size)
{
    if (d->staging && d->textureSize == size)
        return true;
    d->staging.Reset();
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(size.width());
    desc.Height = static_cast<UINT>(size.height());
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    const HRESULT hr = d->device->CreateTexture2D(&desc, nullptr, &d->staging);
    if (FAILED(hr))
    {
        qCWarning(lcQpaDcomp) << "staging texture failed" << Qt::hex << hr;
        return false;
    }
    // 全帧累积纹理：flip 模型的后缓冲每帧轮换，只拷 dirty 区域会让未覆盖部分保留旧内容
    D3D11_TEXTURE2D_DESC frameDesc = desc;
    frameDesc.Usage = D3D11_USAGE_DEFAULT;
    frameDesc.BindFlags = 0;
    frameDesc.CPUAccessFlags = 0;
    if (FAILED(d->device->CreateTexture2D(&frameDesc, nullptr, &d->frameBuffer)))
    {
        qCWarning(lcQpaDcomp) << "frame accumulation texture failed";
        d->staging.Reset();
        return false;
    }
    // 新纹理内容未定义：整帧清零（预乘 alpha 下 0 就是全透明），
    // 之后每次只把 dirty 区域叠加进去
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(d->context->Map(d->staging.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        const qsizetype rowBytes = qsizetype(size.width()) * 4;
        for (qint32 y = 0; y < size.height(); ++y)
        {
            memset(static_cast<uchar*>(mapped.pData) + qsizetype(y) * mapped.RowPitch, 0,
                   static_cast<size_t>(rowBytes));
        }
        d->context->Unmap(d->staging.Get(), 0);
        d->context->CopyResource(d->frameBuffer.Get(), d->staging.Get());
    }
    d->textureSize = size;
    return true;
}

bool MyDockDcomp::present(HWND hwnd, const QImage& image, const QSize& targetSize,
                          const QRect& dirtyRect)
{
    if (hwnd == nullptr || image.isNull() || targetSize.isEmpty())
        return false;
    if (!ensureComposition(hwnd) || !ensureSwapChain(targetSize) || !ensureStaging(targetSize))
        return false;

    // backing store 的格式是 ARGB32_Premultiplied：内存里就是 B,G,R,A 顺序，正好对上
    // DXGI_FORMAT_B8G8R8A8_UNORM（预乘 alpha 由图像本身保证）
    const QImage src = image.format() == QImage::Format_ARGB32_Premultiplied
                           ? image
                           : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    const QRect area = dirtyRect.isValid() ? dirtyRect.intersected(QRect(QPoint(0, 0), targetSize))
                                           : QRect(QPoint(0, 0), targetSize);
    if (area.isEmpty())
        return true;

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(d->context->Map(d->staging.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    // 只拷 dirty 区域的行：按行从源位图取，落到目标对应行偏移上
    auto* dstBase = static_cast<uchar*>(mapped.pData);
    for (int y = area.top(); y <= area.bottom(); ++y)
    {
        const uchar* srcRow = src.constScanLine(y) + qsizetype(area.left()) * 4;
        memcpy(dstBase + qsizetype(y) * mapped.RowPitch + qsizetype(area.left()) * 4, srcRow,
               qsizetype(area.width()) * 4);
    }
    d->context->Unmap(d->staging.Get(), 0);

    D3D11_BOX box = {};
    box.left = UINT(area.left());
    box.right = UINT(area.right() + 1);
    box.top = UINT(area.top());
    box.bottom = UINT(area.bottom() + 1);
    box.front = 0;
    box.back = 1;
    // 先把 dirty 区域叠进全帧累积纹理，再把整帧拷进后缓冲：
    // flip 交换链的每个后缓冲都要有完整内容，否则未覆盖区域会显示上一帧的残影
    d->context->CopySubresourceRegion(d->frameBuffer.Get(), 0, area.left(), area.top(), 0,
                                      d->staging.Get(), 0, &box);
    d->context->CopyResource(d->backBuffer.Get(), d->frameBuffer.Get());

    if (FAILED(d->swapChain->Present(0, 0)))
    {
        qCWarning(lcQpaDcomp) << "Present failed";
        return false;
    }
    // flip model：Present 之后要重新取第 0 号缓冲
    d->backBuffer.Reset();
    if (FAILED(d->swapChain->GetBuffer(0, IID_PPV_ARGS(&d->backBuffer))))
    {
        d->swapChain.Reset();
        d->size = QSize();
        return false;
    }
    d->dcomp->Commit();
    return true;
}

QT_END_NAMESPACE
