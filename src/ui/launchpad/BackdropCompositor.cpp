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

/// @brief 把诊断信息追加到 %TEMP%\my_dock-perf\dock-dcomp.log（MYDOCK_DOCK_LOG=1 时）。
void logLine(const QString& text)
{
    if (qEnvironmentVariableIntValue("MYDOCK_DOCK_LOG") != 1)
    {
        return;
    }
    const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("my_dock-perf"));
    QDir().mkpath(dir);
    QFile file(QDir(dir).filePath(QStringLiteral("dock-dcomp.log")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
    {
        file.write(text.toUtf8());
        file.write("\n");
        file.flush();
    }
}

/**
 * @brief 把 D3D11 纹理读回成 PNG（诊断用）。
 * @param texture 源纹理（非 staging）。
 * @param path 输出文件。
 * @return 成功返回 true。
 */
bool dumpTexture(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* texture,
                 const QString& path)
{
    if (device == nullptr || context == nullptr || texture == nullptr)
    {
        return false;
    }
    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
    {
        return false;
    }
    context->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        return false;
    }
    QImage image(static_cast<int>(desc.Width), static_cast<int>(desc.Height),
                 QImage::Format_ARGB32_Premultiplied);
    for (UINT y = 0; y < desc.Height; ++y)
    {
        memcpy(image.scanLine(static_cast<int>(y)),
               static_cast<const uchar*>(mapped.pData) + qsizetype(y) * mapped.RowPitch,
               qMin<qsizetype>(mapped.RowPitch, qsizetype(desc.Width) * 4));
    }
    context->Unmap(staging.Get(), 0);
    return image.save(path);
}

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
    ComPtr<ID3D11Device> device;              ///< 平台插件的设备（交换链必须建在它上面）
    ComPtr<ID3D11DeviceContext> context;      ///< 设备上下文
    ComPtr<IDCompositionDevice> composition;  ///< 用于提交 visual 变更
    ComPtr<IDCompositionVisual> visual;       ///< UI visual 之下的背景层
    ComPtr<IDXGISwapChain1> swapChain;        ///< composition 交换链（尺寸 = 帧尺寸）
    ComPtr<ID3D11Texture2D> backBuffer;       ///< 交换链缓冲
    std::vector<ComPtr<ID3D11Texture2D>> frames;  ///< 打开的共享纹理
    QSize size;                                   ///< 交换链尺寸
    qreal opacity{1.0};                           ///< 视频层不透明度
    quint64 frameAttempts{0};                     ///< setFrame 调用次数（诊断）
    quint64 framePresents{0};                     ///< 成功 Present 次数（诊断）
    bool ready{false};                            ///< visual 已绑定且交换链可用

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
    logLine(QStringLiteral("compositor: attached to plugin visual"));
    return true;
}

bool BackdropCompositor::setHandles(const QSize& frameSize, const QStringList& handles)
{
    if (m_impl->visual == nullptr || m_impl->device == nullptr || frameSize.isEmpty()
        || handles.isEmpty())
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
        if (FAILED(m_impl->device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter))
            || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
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
                                                         &m_impl->swapChain))
            || FAILED(m_impl->swapChain->GetBuffer(0, IID_PPV_ARGS(&m_impl->backBuffer)))
            || FAILED(m_impl->visual->SetContent(m_impl->swapChain.Get())))
        {
            qCWarning(lcCompositor) << "composition swapchain setup failed";
            m_impl->backBuffer.Reset();
            m_impl->swapChain.Reset();
            return false;
        }
        m_impl->size = frameSize;
    }
    m_impl->applyOpacity();
    m_impl->composition->Commit();
    m_impl->ready = true;
    logLine(QStringLiteral("compositor: handles ok frames=%1 size=%2x%3")
                .arg(m_impl->frames.size())
                .arg(frameSize.width())
                .arg(frameSize.height()));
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
        if (m_impl->frameAttempts < 5)
        {
            logLine(QStringLiteral("compositor: acquire failed hr=%1").arg(qint64(acquired)));
        }
        ++m_impl->frameAttempts;
        return false;
    }
    m_impl->context->CopyResource(m_impl->backBuffer.Get(), source);
    mutex->ReleaseSync(0);
    const HRESULT presentResult = m_impl->swapChain->Present(0, 0);
    if (FAILED(presentResult))
    {
        logLine(QStringLiteral("compositor: present failed hr=%1").arg(qint64(presentResult)));
        return false;
    }
    // 首帧把源纹理与后缓冲各导一张，确认「有没有拿到画面」
    if (m_impl->framePresents == 0 && qEnvironmentVariableIntValue("MYDOCK_DCOMP_DUMP") == 1)
    {
        const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("my_dock-perf"));
        QDir().mkpath(dir);
        const bool srcOk = dumpTexture(m_impl->device.Get(), m_impl->context.Get(), source,
                                       QDir(dir).filePath(QStringLiteral("dcomp-source.png")));
        const bool bbOk = dumpTexture(m_impl->device.Get(), m_impl->context.Get(),
                                      m_impl->backBuffer.Get(),
                                      QDir(dir).filePath(QStringLiteral("dcomp-backbuffer.png")));
        logLine(QStringLiteral("compositor: dump source=%1 backbuffer=%2").arg(srcOk).arg(bbOk));
    }
    ++m_impl->framePresents;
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

void BackdropCompositor::detach()
{
    m_impl->release();
}
}  // namespace my_dock::ui
