/**
 * @file   BackdropCompositor.cpp
 * @brief  BackdropCompositor 的实现：D3D11 + DirectComposition 承载共享纹理。
 */
#include <QLoggingCategory>

#include "ui/launchpad/BackdropCompositor.hpp"

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <dcomp.h>
#include <dxgi1_3.h>
// clang-format on

#include <wrl/client.h>

namespace my_dock::ui
{
namespace
{
Q_LOGGING_CATEGORY(lcCompositor, "mydock.launchpad.compositor")

using Microsoft::WRL::ComPtr;

/**
 * @brief 把字符串形式的句柄解析成 HANDLE。
 * @param text 十进制或 0x 前缀的十六进制。
 * @return 解析成功返回句柄；非法返回 nullptr。
 */
HANDLE parseHandle(const QString& text)
{
    bool ok = false;
    const qulonglong value = text.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)
                                 ? text.mid(2).toULongLong(&ok, 16)
                                 : text.toULongLong(&ok, 10);
    return ok ? reinterpret_cast<HANDLE>(static_cast<quintptr>(value)) : nullptr;
}
}  // namespace

/// @brief 合成器的实现细节。
struct BackdropCompositor::Impl
{
    ComPtr<ID3D11Device> device;                  ///< 本地设备（只用于呈现）
    ComPtr<ID3D11DeviceContext> context;          ///< 设备上下文
    ComPtr<IDCompositionDevice> composition;      ///< DComp 设备
    ComPtr<IDCompositionTarget> target;           ///< 绑定到窗口的合成目标
    ComPtr<IDCompositionVisual> visual;           ///< 承载交换链的 visual
    ComPtr<IDXGISwapChain1> swapChain;            ///< composition 交换链
    ComPtr<ID3D11Texture2D> backBuffer;           ///< 交换链缓冲
    QSize size;                                   ///< 帧尺寸
    std::vector<ComPtr<ID3D11Texture2D>> frames;  ///< 打开的共享纹理
    bool ready{false};                            ///< attach + setHandles 都成功

    /// @brief 释放全部资源。
    void release()
    {
        frames.clear();
        backBuffer.Reset();
        swapChain.Reset();
        visual.Reset();
        target.Reset();
        composition.Reset();
        context.Reset();
        device.Reset();
        size = QSize();
        ready = false;
    }
};

/// @brief 构造：不创建任何设备。
BackdropCompositor::BackdropCompositor() : m_impl(new Impl)
{
}

/// @brief 析构：释放 D3D11 与 DComp 资源。
BackdropCompositor::~BackdropCompositor()
{
    detach();
    delete m_impl;
    m_impl = nullptr;
}

bool BackdropCompositor::attach(void* hwnd)
{
    if (hwnd == nullptr)
    {
        return false;
    }
    if (m_impl->target != nullptr)
    {
        return true;
    }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
                                   D3D11_SDK_VERSION, &m_impl->device, nullptr, &m_impl->context);
    if (FAILED(hr))
    {
        qCWarning(lcCompositor) << "D3D11CreateDevice failed" << static_cast<qint64>(hr);
        return false;
    }
    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(m_impl->device.As(&dxgiDevice)))
    {
        m_impl->release();
        return false;
    }
    hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&m_impl->composition));
    if (FAILED(hr))
    {
        qCWarning(lcCompositor) << "DCompositionCreateDevice failed" << static_cast<qint64>(hr);
        m_impl->release();
        return false;
    }
    // topmost=FALSE：visual 在窗口内容之下，图标层由 Qt 绘制在上面
    hr = m_impl->composition->CreateTargetForHwnd(static_cast<HWND>(hwnd), FALSE, &m_impl->target);
    if (FAILED(hr))
    {
        qCWarning(lcCompositor) << "CreateTargetForHwnd failed" << static_cast<qint64>(hr);
        m_impl->release();
        return false;
    }
    if (FAILED(m_impl->composition->CreateVisual(&m_impl->visual)) ||
        FAILED(m_impl->target->SetRoot(m_impl->visual.Get())) ||
        FAILED(m_impl->composition->Commit()))
    {
        qCWarning(lcCompositor) << "DComp visual setup failed";
        m_impl->release();
        return false;
    }
    return true;
}

bool BackdropCompositor::setHandles(const QSize& frameSize, const QStringList& handles)
{
    if (m_impl->target == nullptr || frameSize.isEmpty() || handles.isEmpty())
    {
        return false;
    }
    m_impl->frames.clear();
    for (const QString& text : handles)
    {
        const HANDLE handle = parseHandle(text);
        if (handle == nullptr)
        {
            continue;
        }
        ComPtr<ID3D11Device1> device1;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(m_impl->device.As(&device1)) ||
            FAILED(device1->OpenSharedResource1(handle, IID_PPV_ARGS(&texture))))
        {
            qCWarning(lcCompositor) << "OpenSharedResource1 failed";
            continue;
        }
        m_impl->frames.push_back(texture);
    }
    if (m_impl->frames.empty())
    {
        return false;
    }
    // 交换链承载其中一张：每帧把共享纹理拷进来再 Present
    m_impl->backBuffer.Reset();
    m_impl->swapChain.Reset();
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(m_impl->device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
    {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(frameSize.width());
    desc.Height = static_cast<UINT>(frameSize.height());
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Scaling = DXGI_SCALING_STRETCH;
    if (FAILED(factory->CreateSwapChainForComposition(m_impl->device.Get(), &desc, nullptr,
                                                      &m_impl->swapChain)) ||
        FAILED(m_impl->swapChain->GetBuffer(0, IID_PPV_ARGS(&m_impl->backBuffer))) ||
        FAILED(m_impl->visual->SetContent(m_impl->swapChain.Get())))
    {
        qCWarning(lcCompositor) << "composition swapchain setup failed";
        return false;
    }
    m_impl->size = frameSize;
    m_impl->ready = SUCCEEDED(m_impl->composition->Commit());
    return m_impl->ready;
}

bool BackdropCompositor::showSolid(const QSize& size, qint32 red, qint32 green, qint32 blue)
{
    if (m_impl->target == nullptr || size.isEmpty())
    {
        return false;
    }
    m_impl->backBuffer.Reset();
    m_impl->swapChain.Reset();
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(m_impl->device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
    {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(size.width());
    desc.Height = static_cast<UINT>(size.height());
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Scaling = DXGI_SCALING_STRETCH;
    if (FAILED(factory->CreateSwapChainForComposition(m_impl->device.Get(), &desc, nullptr,
                                                      &m_impl->swapChain)) ||
        FAILED(m_impl->swapChain->GetBuffer(0, IID_PPV_ARGS(&m_impl->backBuffer))))
    {
        return false;
    }
    ComPtr<ID3D11RenderTargetView> view;
    if (FAILED(m_impl->device->CreateRenderTargetView(m_impl->backBuffer.Get(), nullptr, &view)))
    {
        return false;
    }
    const FLOAT color[4] = {red / 255.0F, green / 255.0F, blue / 255.0F, 1.0F};
    m_impl->context->ClearRenderTargetView(view.Get(), color);
    m_impl->swapChain->Present(0, 0);
    if (FAILED(m_impl->visual->SetContent(m_impl->swapChain.Get())))
    {
        return false;
    }
    m_impl->ready = SUCCEEDED(m_impl->composition->Commit());
    return m_impl->ready;
}

bool BackdropCompositor::setFrame(qint32 index)
{
    if (!m_impl->ready || index < 0 || index >= static_cast<qint32>(m_impl->frames.size()))
    {
        return false;
    }
    ID3D11Texture2D* source = m_impl->frames[static_cast<size_t>(index)].Get();
    ComPtr<IDXGIKeyedMutex> mutex;
    if (FAILED(source->QueryInterface(IID_PPV_ARGS(&mutex))))
    {
        return false;
    }
    // WAIT_TIMEOUT 是成功码：只认 S_OK / WAIT_ABANDONED
    const HRESULT acquired = mutex->AcquireSync(0, 0);
    if (acquired != S_OK && acquired != WAIT_ABANDONED)
    {
        return false;
    }
    m_impl->context->CopyResource(m_impl->backBuffer.Get(), source);
    mutex->ReleaseSync(0);
    if (FAILED(m_impl->swapChain->Present(0, 0)))
    {
        return false;
    }
    // flip model：Present 后重新取第 0 号缓冲
    m_impl->backBuffer.Reset();
    if (FAILED(m_impl->swapChain->GetBuffer(0, IID_PPV_ARGS(&m_impl->backBuffer))))
    {
        m_impl->ready = false;
        return false;
    }
    return SUCCEEDED(m_impl->composition->Commit());
}

void BackdropCompositor::setOpacity(qreal opacity)
{
    if (m_impl->visual == nullptr || m_impl->composition == nullptr)
    {
        return;
    }
    const float clamped = static_cast<float>(qBound(0.0, opacity, 1.0));
    // 透明度挂在 effect group 上（IDCompositionVisual 本身没有 SetOpacity）
    ComPtr<IDCompositionEffectGroup> effect;
    if (FAILED(m_impl->composition->CreateEffectGroup(&effect)) || effect == nullptr)
    {
        return;
    }
    effect->SetOpacity(clamped);
    m_impl->visual->SetEffect(effect.Get());
    m_impl->composition->Commit();
}

bool BackdropCompositor::isReady() const
{
    return m_impl->ready;
}

void BackdropCompositor::detach()
{
    m_impl->release();
}
}  // namespace my_dock::ui
