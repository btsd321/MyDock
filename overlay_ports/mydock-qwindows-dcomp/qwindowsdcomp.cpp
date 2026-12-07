// Copyright (C) 2026 my_dock contributors.
// SPDX-License-Identifier: LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
//
// my_dock fork 增加：DirectComposition 承载 Qt raster 内容的实现。
//
// 每帧流程：backing store 位图 → DYNAMIC staging 纹理（只写 dirty 区域）→ 全帧累积纹理
// → composition swapchain 后缓冲 → Present。swapchain 是 flip 模型、只有两张缓冲，
// Present 之后取回的第 0 号缓冲内容不确定，所以每次都要整帧拷贝，见 present()。
//
// 设备（D3D11 / DComp / 窗口 target）随窗口句柄存在，纹理与 swapchain 随尺寸存在；
// 窗口或尺寸变化时各自重建，统一入口是 resetTarget() 与三个 ensure*()。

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

/**
 * @brief DirectComposition 承载的全部状态。
 * @note 成员分两类：与窗口句柄绑定的（dcomp / target / visual 树）和与尺寸绑定的
 *       （swapchain / 后缓冲 / staging / 全帧累积纹理）。两类都用 HWND 或 QSize 做失效判断，
 *       resetTarget() 一次清掉，保证下一次 present 按当前窗口与尺寸重新创建。
 */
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
    bool needFullFrame{false};  ///< 纹理或交换链刚重建，必须整帧上传（累积内容已丢）

    /**
     * @brief 丢弃与窗口、尺寸绑定的全部状态，保留 D3D 设备供下次复用。
     * @note frameBuffer 与 textureSize 必须一起清：留着旧累积纹理或旧尺寸，
     *       下一次 present 的复用判据（textureSize）会认为纹理还是给当前尺寸建的。
     */
    void resetTarget()
    {
        backBuffer.Reset();
        swapChain.Reset();
        uiVisual.Reset();
        root.Reset();
        target.Reset();
        dcomp.Reset();
        staging.Reset();
        frameBuffer.Reset();
        hwnd = nullptr;
        size = QSize();
        textureSize = QSize();
    }
};

/**
 * @brief 构造承载对象：只建私有状态，D3D 设备等第一次用到窗口时才创建。
 */
MyDockDcomp::MyDockDcomp() : d(new MyDockDcompPrivate)
{
}

/**
 * @brief 析构：释放全部 COM 对象与 D3D 设备。
 */
MyDockDcomp::~MyDockDcomp()
{
    release();
    delete d;
    d = nullptr;
}

/**
 * @brief 释放与窗口、设备相关的全部资源。
 * @note 同一个对象释放后可以绑定新窗口，D3D 设备会重新创建。
 */
void MyDockDcomp::release()
{
    if (d == nullptr)
        return;
    d->resetTarget();
    d->context.Reset();
    d->device.Reset();
}

/**
 * @brief 确保 D3D11 设备与上下文就绪。
 * @return 设备可用返回 true；创建失败返回 false。
 * @note BGRA 支持必须开：composition swapchain 的格式是 B8G8R8A8_UNORM，
 *       缺 D3D11_CREATE_DEVICE_BGRA_SUPPORT 时 DCompositionCreateDevice 会拒绝这台设备。
 */
bool MyDockDcomp::ensureDevice()
{
    if (d->device)
        return true;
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

/**
 * @brief 确保指定窗口的 DirectComposition 设备、target 与 visual 树就绪。
 * @param hwnd 目标窗口（必须带 WS_EX_NOREDIRECTIONBITMAP）。
 * @return 绑定成功返回 true；任何一步失败都会清空已建部分并返回 false。
 * @note 窗口句柄变化时整套重建；visual 树是 root（无内容）→ [背景 visual, UI visual]。
 */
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

/**
 * @brief 在 UI visual 之下插一个空 visual，供应用方挂视频层。
 * @param hwnd 目标窗口。
 * @return 新增 visual 的 `IDCompositionVisual*`（已 AddRef）；失败返回 nullptr。
 * @note 返回裸指针是 COM 语义：调用方负责 Release。
 */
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

/**
 * @brief 取这个窗口使用的 D3D11 设备。
 * @param hwnd 目标窗口。
 * @return `ID3D11Device*`（生命周期归本对象）；失败返回 nullptr。
 * @note 应用方必须用同一台设备建 composition swapchain，否则挂不到 visual 上。
 */
void* MyDockDcomp::d3dDevice(HWND hwnd)
{
    if (hwnd == nullptr || !ensureComposition(hwnd))
        return nullptr;
    return d->device.Get();
}

/**
 * @brief 取这个窗口使用的 IDCompositionDevice。
 * @param hwnd 目标窗口。
 * @return `IDCompositionDevice*`（生命周期归本对象）；失败返回 nullptr。
 * @note 应用方改完 visual 需要自己调用 Commit。
 */
void* MyDockDcomp::compositionDevice(HWND hwnd)
{
    if (hwnd == nullptr || !ensureComposition(hwnd))
        return nullptr;
    return d->dcomp.Get();
}

/**
 * @brief 确保交换链容量不小于目标尺寸（只增不减，窗口小幅变化不重建）。
 * @param size 目标像素尺寸（即 backing store 位图尺寸）。
 * @return 可用返回 true；失败返回 false 并清掉已建部分。
 * @note 容量按 256x64
 * 向上取整申请并长期复用：窗口宽度会随图标悬停放大在几十像素范围内

 * *
 * 反复变化（实测一次滑动 220 次），每次重建都会出现空帧。两张缓冲、flip
 * sequential，

 * * 格式固定 B8G8R8A8_UNORM + 预乘 alpha；超出窗口的部分由 DWM 按窗口矩形裁掉。
 */
bool MyDockDcomp::ensureSwapChain(const QSize& size)
{
    // 只增不减：窗口宽度随图标悬停放大在几十像素范围内反复变化（实测一次滑动能变 220 次），
    // 每次都重建交换链既慢又会出现空帧。这里按 256x64 向上取整申请容量，窗口不超过容量就复用
    if (d->swapChain && d->backBuffer && d->size.width() >= size.width() &&
        d->size.height() >= size.height())
        return true;
    if (!d->dcomp)
        return false;
    const QSize capacity(qMax(256, ((size.width() + 255) / 256) * 256),
                         qMax(64, ((size.height() + 63) / 64) * 64));
    // 尺寸超出容量：重建 composition swapchain（预乘 alpha，两张缓冲）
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
    desc.Width = static_cast<UINT>(capacity.width());
    desc.Height = static_cast<UINT>(capacity.height());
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
    d->size = capacity;
    // 新交换链里没有任何内容：下一次必须整帧上传，否则未覆盖区域是透明的
    d->needFullFrame = true;
    return true;
}

/**
 * @brief 确保 staging 纹理与全帧累积纹理的容量不小于目标尺寸（只增不减）。
 * @param size 目标像素尺寸。
 * @return 两张纹理都可用且累积纹理已清零返回 true；任何一步失败返回 false 并清掉已建部分。
 * @note 新建的纹理内容未定义：这里把整帧清零（预乘 alpha 下 0 就是全透明），之后每次
 *       present 只往累积纹理里叠加 dirty 区域。
 * @note 清零失败也必须报 false：留下未初始化内容会让屏幕上出现随机像素；
 *       清掉纹理后下一次 present 会重建，代价只是一次分配与整帧拷贝。
 */
bool MyDockDcomp::ensureStaging(const QSize& size)
{
    // 与交换链同一套容量语义：现有纹理不小于当前窗口就复用（d->size 是交换链申请的容量）
    if (d->staging && d->frameBuffer && d->textureSize.width() >= size.width() &&
        d->textureSize.height() >= size.height())
        return true;
    const QSize capacity = d->size.isValid() ? d->size : size;
    d->staging.Reset();
    d->frameBuffer.Reset();
    d->textureSize = QSize();
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(capacity.width());
    desc.Height = static_cast<UINT>(capacity.height());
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
    // 新纹理内容未定义：整帧清零（预乘 alpha 下 0 就是全透明）
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const HRESULT mapHr = d->context->Map(d->staging.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(mapHr))
    {
        // Map 失败时 staging 里没有清零后的内容，不能让调用方当成功继续用
        qCWarning(lcQpaDcomp) << "staging map for clear failed" << Qt::hex << mapHr;
        d->staging.Reset();
        d->frameBuffer.Reset();
        return false;
    }
    const qsizetype rowBytes = qsizetype(capacity.width()) * 4;
    for (qint32 y = 0; y < capacity.height(); ++y)
    {
        memset(static_cast<uchar*>(mapped.pData) + qsizetype(y) * mapped.RowPitch, 0,
               static_cast<size_t>(rowBytes));
    }
    d->context->Unmap(d->staging.Get(), 0);
    d->context->CopyResource(d->frameBuffer.Get(), d->staging.Get());
    d->textureSize = capacity;
    d->needFullFrame = true;
    return true;
}

/**
 * @brief 把整窗位图的 dirtyRect 区域送到屏幕上。
 * @param hwnd 目标窗口。
 * @param image backing store 位图；ARGB32_Premultiplied 时零转换。
 * @param targetSize 目标像素尺寸，swapchain 与纹理都按它创建。
 * @param dirtyRect 这次要更新的区域（窗口坐标）；无效时按整幅 targetSize 处理。
 * @return 这一帧已提交返回 true；设备、纹理或 Present 失败返回 false，由调用方回退。
 * @note 裁剪区域同时与 image 矩形取交集：源图可能比 targetSize 小（backing store 刚 resize
 *       还没同步尺寸），只按 targetSize 裁剪会让下面的逐行读取越过源图末尾。
 * @note 非预乘格式在拷贝时逐行换算，不再整图 convertToFormat：后者每帧都要在 GUI 线程做
 *       一次全图转换 + 深拷贝，代价与窗口面积成正比。代价是逐像素乘 alpha 比 memcpy 慢，
 *       但只作用于 dirty 区域，而 backing store 正常就是预乘格式，走不到这条分支。
 */
bool MyDockDcomp::present(HWND hwnd, const QImage& image, const QSize& targetSize,
                          const QRect& dirtyRect)
{
    if (hwnd == nullptr || image.isNull() || targetSize.isEmpty())
        return false;
    if (!ensureComposition(hwnd))
        return false;

    const QRect targetRect(QPoint(0, 0), targetSize);
    const QRect sourceRect(QPoint(0, 0), image.size());

    // 窗口尺寸刚变化、backing store 还没跟上（Qt 先改窗口尺寸再重画）：继续呈现上一帧，
    // DWM 会把它拉伸到新尺寸。此时若重建交换链，新后缓冲是空的、而这次 flush 只覆盖旧尺寸
    // 的区域，屏幕上就会闪一下空白/残影——dock 悬停放大时正是这种时序
    if (d->swapChain != nullptr && d->size != targetSize && !sourceRect.contains(targetRect))
    {
        if (SUCCEEDED(d->swapChain->Present(0, 0)))
        {
            return true;
        }
    }

    if (!ensureSwapChain(targetSize) || !ensureStaging(targetSize))
        return false;

    // 无效的 dirtyRect 表示「整幅重画」；两种来源都再与源图矩形求交，理由见函数注释
    const QRect area = (dirtyRect.isValid() ? dirtyRect : targetRect)
                           .intersected(targetRect)
                           .intersected(sourceRect);
    // 纹理/交换链刚重建时累积内容已清零：这次必须整帧上传，否则只有 dirty 区域有内容、
    // 其余区域是透明的，屏幕上就是一闪
    const QRect uploadRect = d->needFullFrame ? targetRect.intersected(sourceRect) : area;
    d->needFullFrame = false;
    if (uploadRect.isEmpty())
        return true;

    // 源格式决定拷贝方式。backing store 的格式是 ARGB32_Premultiplied：内存里就是
    // B,G,R,A 顺序，正好对上 DXGI_FORMAT_B8G8R8A8_UNORM（预乘 alpha 由图像本身保证）。
    // RGB32 的 alpha 字节恒为 0xFF，同样可以直接搬；ARGB32 是直通 alpha，要逐像素乘；
    // 索引色等少见格式才回退到整图转换（Qt 的 backing store 不会给出这些格式）。
    const QImage* source = &image;
    QImage converted;
    bool premultiplyRows = false;
    switch (image.format())
    {
        case QImage::Format_ARGB32_Premultiplied:
        case QImage::Format_RGB32:
            break;
        case QImage::Format_ARGB32:
            premultiplyRows = true;
            break;
        default:
            converted = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            if (converted.isNull())
                return false;
            source = &converted;
            break;
    }
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(d->context->Map(d->staging.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    // 只拷 dirty 区域的行：按行从源位图取，落到目标对应行偏移上
    auto* dstBase = static_cast<uchar*>(mapped.pData);
    for (qint32 y = uploadRect.top(); y <= uploadRect.bottom(); ++y)
    {
        const uchar* srcRow = source->constScanLine(y) + qsizetype(uploadRect.left()) * 4;
        uchar* dstRow = dstBase + qsizetype(y) * mapped.RowPitch + qsizetype(uploadRect.left()) * 4;
        if (!premultiplyRows)
        {
            memcpy(dstRow, srcRow, qsizetype(uploadRect.width()) * 4);
            continue;
        }
        // ARGB32 → 预乘：逐通道乘 alpha 并四舍五入，避免整体偏暗
        for (qsizetype x = 0; x < qsizetype(uploadRect.width()); ++x)
        {
            const qsizetype offset = x * 4;
            const qint32 alpha = srcRow[offset + 3];
            dstRow[offset] = uchar((srcRow[offset] * alpha + 127) / 255);
            dstRow[offset + 1] = uchar((srcRow[offset + 1] * alpha + 127) / 255);
            dstRow[offset + 2] = uchar((srcRow[offset + 2] * alpha + 127) / 255);
            dstRow[offset + 3] = uchar(alpha);
        }
    }
    d->context->Unmap(d->staging.Get(), 0);

    D3D11_BOX box = {};
    box.left = UINT(uploadRect.left());
    box.right = UINT(uploadRect.right() + 1);
    box.top = UINT(uploadRect.top());
    box.bottom = UINT(uploadRect.bottom() + 1);
    box.front = 0;
    box.back = 1;
    // 先把 dirty 区域叠进全帧累积纹理，再把整帧拷进后缓冲：
    // flip 交换链的每个后缓冲都要有完整内容，否则未覆盖区域会显示上一帧的残影
    d->context->CopySubresourceRegion(d->frameBuffer.Get(), 0, uploadRect.left(), uploadRect.top(),
                                      0, d->staging.Get(), 0, &box);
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
