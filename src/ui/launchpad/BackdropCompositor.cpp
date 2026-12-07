/**
 * @file   BackdropCompositor.cpp
 * @brief  BackdropCompositor 的实现：共享纹理 → composition 交换链 → 插件的 DComp visual。
 */
#include <QDir>
#include <QFile>
#include <QImage>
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
#include <dxgi1_2.h>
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
    ComPtr<ID3D11Device> device;                  ///< 平台插件的设备（交换链必须建在它上面）
    ComPtr<ID3D11DeviceContext> context;          ///< 设备上下文
    ComPtr<IDCompositionDevice> composition;      ///< 用于提交 visual 变更
    ComPtr<IDCompositionVisual> visual;           ///< UI visual 之下的背景层
    ComPtr<IDXGISwapChain1> swapChain;            ///< composition 交换链（尺寸 = 帧尺寸）
    ComPtr<ID3D11Texture2D> backBuffer;           ///< 交换链缓冲
    std::vector<ComPtr<ID3D11Texture2D>> frames;  ///< 打开的共享纹理
    QSize size;
    QSize lastFrameSize;      ///< 最近一次成功打开的帧尺寸（重绑后据此重开）
    QStringList lastHandles;  ///< 最近一次成功打开的共享纹理句柄（重绑后据此重开）
    qreal opacity{1.0};       ///< 视频层不透明度
    bool ready{false};        ///< visual 已绑定且交换链可用

    /// @brief 释放全部资源。
    void release()
    {
        frames.clear();
        backBuffer.Reset();
        swapChain.Reset();
        visual.Reset();
        composition.Reset();
        context.Reset();
        device.Reset();
        size = QSize();
        ready = false;
    }

    /// @brief 把当前不透明度应用到 visual 上。
    void applyOpacity()
    {
        if (visual == nullptr || composition == nullptr)
        {
            return;
        }
        ComPtr<IDCompositionEffectGroup> effect;
        if (FAILED(composition->CreateEffectGroup(&effect)) || effect == nullptr)
        {
            return;
        }
        effect->SetOpacity(static_cast<float>(qBound(0.0, opacity, 1.0)));
        visual->SetEffect(effect.Get());
        composition->Commit();
    }
};

/// @brief 构造：不创建任何设备（设备由平台插件提供）。
BackdropCompositor::BackdropCompositor() : m_impl(new Impl)
{
}

/// @brief 析构：释放交换链与引用。
BackdropCompositor::~BackdropCompositor()
{
    delete m_impl;
    m_impl = nullptr;
}

bool BackdropCompositor::attachToVisual(void* visual, void* d3dDevice, void* compositionDevice)
{
    if (visual == nullptr || d3dDevice == nullptr || compositionDevice == nullptr)
    {
        return false;
    }
    m_impl->release();
    // 三个指针都由平台插件持有；这里 AddRef 保证生命周期覆盖本对象
    m_impl->visual = static_cast<IDCompositionVisual*>(visual);
    m_impl->visual->AddRef();
    m_impl->device = static_cast<ID3D11Device*>(d3dDevice);
    m_impl->device->AddRef();
    m_impl->composition = static_cast<IDCompositionDevice*>(compositionDevice);
    m_impl->composition->AddRef();
    m_impl->device->GetImmediateContext(&m_impl->context);
    if (m_impl->context == nullptr)
    {
        m_impl->release();
        return false;
    }
    m_impl->applyOpacity();
    // 重绑（visual 被插件重建）后宿主不会再发 textureHandles：用上次的句柄自己重开一次，
    // 否则新 visual 没有内容，表现为重新打开启动台背景全透明
    if (!m_impl->lastHandles.isEmpty())
    {
        const QSize frameSize = m_impl->lastFrameSize;
        const QStringList handles = m_impl->lastHandles;
        m_impl->lastHandles.clear();
        setHandles(frameSize, handles);
    }
    return true;
}

bool BackdropCompositor::setHandles(const QSize& frameSize, const QStringList& handles)
{
    if (m_impl->visual == nullptr || m_impl->device == nullptr || frameSize.isEmpty() ||
        handles.isEmpty())
    {
        return false;
    }
    m_impl->frames.clear();
    ComPtr<ID3D11Device1> device1;
    if (FAILED(m_impl->device.As(&device1)))
    {
        return false;
    }
    for (const QString& text : handles)
    {
        const HANDLE handle = parseHandle(text);
        if (handle == nullptr)
        {
            continue;
        }
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(device1->OpenSharedResource1(handle, IID_PPV_ARGS(&texture))))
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

    // 交换链按帧尺寸建：帧与窗口同尺寸（窗口呈现方式下宿主出全分辨率帧），DWM 1:1 合成
    if (m_impl->swapChain == nullptr || m_impl->size != frameSize)
    {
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
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        desc.Width = static_cast<UINT>(frameSize.width());
        desc.Height = static_cast<UINT>(frameSize.height());
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        desc.Scaling = DXGI_SCALING_STRETCH;
        if (FAILED(factory->CreateSwapChainForComposition(m_impl->device.Get(), &desc, nullptr,
                                                          &m_impl->swapChain)) ||
            FAILED(m_impl->swapChain->GetBuffer(0, IID_PPV_ARGS(&m_impl->backBuffer))) ||
            FAILED(m_impl->visual->SetContent(m_impl->swapChain.Get())))
        {
            qCWarning(lcCompositor) << "composition swapchain setup failed";
            m_impl->backBuffer.Reset();
            m_impl->swapChain.Reset();
            // 交换链没了就不能再声称「可呈现」：否则后续 setFrame 会解引用空的交换链
            m_impl->ready = false;
            return false;
        }
        m_impl->size = frameSize;
    }
    m_impl->applyOpacity();
    m_impl->composition->Commit();
    m_impl->ready = true;
    // 记下句柄：窗口重新显示时插件会重建 visual，重绑后要靠它们把纹理重新打开
    m_impl->lastFrameSize = frameSize;
    m_impl->lastHandles = handles;
    return true;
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
    const HRESULT presentResult = m_impl->swapChain->Present(0, 0);
    if (FAILED(presentResult))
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
    m_impl->opacity = qBound(0.0, opacity, 1.0);
    m_impl->applyOpacity();
}

bool BackdropCompositor::isReady() const
{
    return m_impl->ready;
}

bool BackdropCompositor::isAttached() const
{
    return m_impl->visual != nullptr;
}

void BackdropCompositor::detach()
{
    m_impl->release();
}
}  // namespace my_dock::ui
