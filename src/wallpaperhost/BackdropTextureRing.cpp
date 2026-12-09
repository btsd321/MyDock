/**
 * @file   BackdropTextureRing.cpp
 * @brief  BackdropTextureRing 的实现：共享 NT 句柄纹理环与帧级互斥。
 */
#include <QLoggingCategory>

#include "wallpaper/common/geometry/BackdropGeometry.hpp"
#include "wallpaperhost/BackdropTextureRing.hpp"

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
// clang-format on

#include <mutex>

#include <wrl/client.h>

namespace my_dock::wallpaperhost
{
namespace
{
Q_LOGGING_CATEGORY(lcRing, "mydock.wallpaper.texturering")

/**
 * @brief 关掉已经复制进目标进程的那批句柄。
 * @param targetProcess 目标进程句柄（需 `PROCESS_DUP_HANDLE`）。
 * @param handles 目标进程里的句柄数值。
 * @note 这些数值只在目标进程里有效：在本进程直接 `CloseHandle()` 既关不掉它，还可能误关一个
 *       数值相同的本地句柄。正确做法是带 `DUPLICATE_CLOSE_SOURCE` 再复制一次 —— 源句柄在目标
 *       进程里被关掉，本进程拿到的那个副本随后由 `CloseHandle()` 释放。
 */
void closeRemoteHandles(HANDLE targetProcess, const std::vector<void*>& handles)
{
    for (void* handle : handles)
    {
        HANDLE local = nullptr;
        if (DuplicateHandle(targetProcess, static_cast<HANDLE>(handle), GetCurrentProcess(), &local,
                            0, FALSE, DUPLICATE_CLOSE_SOURCE) == 0)
        {
            continue;
        }
        CloseHandle(local);
    }
}
}  // namespace

/// @brief 环的实现细节。
struct BackdropTextureRing::Impl
{
    Microsoft::WRL::ComPtr<ID3D11Device> ownDevice;                 ///< 分配共享纹理的设备
    Microsoft::WRL::ComPtr<ID3D11Device> sourceDevice;              ///< 解码器设备（开代理用）
    std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> textures;  ///< 环内纹理
    std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> proxies;   ///< 源设备上的代理纹理
    std::vector<HANDLE> handles;                                    ///< 每张纹理的共享句柄
    QSize size;                                                     ///< 帧尺寸
    qint32 index{-1};                                               ///< 最近写入的下标
    qint32 generation{0};                                           ///< 环代号（重建递增）
    /// 只保护 `generation` / `size` / `handles` 这三项的读取（加锁点是 `generation()`、
    /// `frameSize()`、`duplicateHandlesInto()`）；其余字段与 `create()` / `destroy()` /
    /// `attachProxies()` / `beginWrite()` / `endWrite()` / `submit()` 都约定只由出帧线程调用，
    /// 不加锁 —— 这些调用里有 D3D 操作，在锁内做会把出帧线程和等锁的一方一起卡住几十毫秒。
    mutable std::mutex mutex;

    /// @brief 释放纹理与句柄。
    void release()
    {
        for (HANDLE handle : handles)
        {
            if (handle != nullptr)
            {
                CloseHandle(handle);
            }
        }
        handles.clear();
        textures.clear();
        proxies.clear();
        sourceDevice.Reset();
        ownDevice.Reset();
        size = QSize();
        index = -1;
    }
};

/// @brief 构造：不分配显存。
BackdropTextureRing::BackdropTextureRing() : m_impl(new Impl)
{
}

/// @brief 析构：释放纹理与句柄。
BackdropTextureRing::~BackdropTextureRing()
{
    destroy();
    delete m_impl;
    m_impl = nullptr;
}

bool BackdropTextureRing::create(const QSize& size, qint32 count)
{
    if (size.isEmpty() || count < 2)
    {
        return false;
    }
    if (m_impl->size == size && static_cast<qint32>(m_impl->textures.size()) == count)
    {
        return true;
    }
    m_impl->release();

    // 共享纹理在**本环自己的设备**上分配：在解码器设备上分配会阻塞（实测）；解码器设备
    // 只用来打开代理纹理，这是社区通行做法（自有共享纹理 + OpenSharedResource + 拷贝）
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    qCInfo(lcRing) << "step: D3D11CreateDevice";
    Microsoft::WRL::ComPtr<ID3D11Device> ownDevice;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
                                 D3D11_SDK_VERSION, &ownDevice, nullptr, nullptr)))
    {
        qCWarning(lcRing) << "cannot create ring device";
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(size.width());
    desc.Height = static_cast<UINT>(size.height());
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

    for (qint32 i = 0; i < count; ++i)
    {
        qCInfo(lcRing) << "step: slot" << i << "CreateTexture2D";
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        if (FAILED(ownDevice->CreateTexture2D(&desc, nullptr, &texture)))
        {
            qCWarning(lcRing) << "CreateTexture2D failed for ring slot" << i;
            m_impl->release();
            return false;
        }
        qCInfo(lcRing) << "step: slot" << i << "CreateSharedHandle";
        Microsoft::WRL::ComPtr<IDXGIResource1> resource;
        if (FAILED(texture.As(&resource)))
        {
            m_impl->release();
            return false;
        }
        HANDLE handle = nullptr;
        if (FAILED(resource->CreateSharedHandle(
                nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle)))
        {
            qCWarning(lcRing) << "CreateSharedHandle failed for ring slot" << i;
            m_impl->release();
            return false;
        }
        // 创建后的 keyed mutex 由本进程持有（key 0）：不主动归还，对端永远拿不到锁
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
        if (SUCCEEDED(texture.As(&mutex)))
        {
            mutex->ReleaseSync(0);
        }
        m_impl->textures.push_back(texture);
        m_impl->handles.push_back(handle);
    }

    m_impl->ownDevice = ownDevice;
    m_impl->size = size;
    m_impl->index = -1;
    ++m_impl->generation;
    qCInfo(lcRing) << "ring created" << size << "slots" << count << "generation"
                   << m_impl->generation;
    return true;
}

bool BackdropTextureRing::attachProxies(ID3D11Device* device)
{
    if (device == nullptr || m_impl->textures.empty())
    {
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D11Device1> device1;
    qCInfo(lcRing) << "attachProxies: step QueryInterface(ID3D11Device1)";
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device1))))
    {
        qCWarning(lcRing) << "decoder device has no ID3D11Device1";
        return false;
    }
    m_impl->proxies.clear();
    for (size_t i = 0; i < m_impl->handles.size(); ++i)
    {
        qCInfo(lcRing) << "attachProxies: opening slot" << static_cast<qint32>(i);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> proxy;
        if (FAILED(device1->OpenSharedResource1(m_impl->handles[i], IID_PPV_ARGS(&proxy))))
        {
            qCWarning(lcRing) << "OpenSharedResource1 failed for ring slot"
                              << static_cast<qint32>(i);
            m_impl->proxies.clear();
            return false;
        }
        m_impl->proxies.push_back(proxy);
    }
    m_impl->sourceDevice = device;
    qCInfo(lcRing) << "attachProxies: ready";
    return true;
}

qint32 BackdropTextureRing::generation() const
{
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->generation;
}

QSize BackdropTextureRing::frameSize() const
{
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->size;
}

qint32 BackdropTextureRing::textureCount() const
{
    return static_cast<qint32>(m_impl->textures.size());
}

ID3D11Texture2D* BackdropTextureRing::beginWrite(qint32* index)
{
    // textures 与 proxies 必须一一对应：环重建（release）后 proxies 是空的，
    // OpenSharedResource1 失败也会留下「有纹理但没有代理」的状态，此时按纹理数索引会越界
    if (index == nullptr || m_impl->textures.empty() ||
        m_impl->proxies.size() != m_impl->textures.size())
    {
        return nullptr;
    }
    const qint32 next =
        wallpaper::nextRingIndex(m_impl->index, static_cast<qint32>(m_impl->textures.size()));
    if (next < 0)
    {
        return nullptr;
    }
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
    if (FAILED(m_impl->proxies[next].As(&mutex)))
    {
        return nullptr;
    }
    // WAIT_TIMEOUT 是成功码，只能用「是否 S_OK / WAIT_ABANDONED」判断拿没拿到锁
    const HRESULT acquired = mutex->AcquireSync(0, 0);
    if (acquired != S_OK && acquired != WAIT_ABANDONED)
    {
        return nullptr;
    }
    *index = next;
    return m_impl->proxies[next].Get();
}

void BackdropTextureRing::endWrite(qint32 index)
{
    if (index < 0 || index >= static_cast<qint32>(m_impl->textures.size()))
    {
        return;
    }
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
    if (SUCCEEDED(m_impl->proxies[index].As(&mutex)))
    {
        mutex->ReleaseSync(0);
    }
    m_impl->index = index;
}

qint32 BackdropTextureRing::submit(ID3D11DeviceContext* context, ID3D11Texture2D* source)
{
    if (context == nullptr || source == nullptr || m_impl->textures.empty())
    {
        return -1;
    }
    D3D11_TEXTURE2D_DESC sourceDesc{};
    source->GetDesc(&sourceDesc);
    // CopyResource 要求完整描述一致：只比宽高会在格式/mip/array/sample 不符时静默失败
    if (static_cast<qint32>(sourceDesc.Width) != m_impl->size.width() ||
        static_cast<qint32>(sourceDesc.Height) != m_impl->size.height() ||
        sourceDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || sourceDesc.MipLevels != 1 ||
        sourceDesc.ArraySize != 1 || sourceDesc.SampleDesc.Count != 1)
    {
        qCWarning(lcRing) << "source texture does not match ring format/size";
        return -1;
    }
    const qint32 next =
        wallpaper::nextRingIndex(m_impl->index, static_cast<qint32>(m_impl->textures.size()));
    if (next < 0)
    {
        return -1;
    }
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
    if (FAILED(m_impl->proxies[next].As(&mutex)))
    {
        return -1;
    }
    const HRESULT acquired = mutex->AcquireSync(0, 0);
    if (acquired != S_OK && acquired != WAIT_ABANDONED)
    {
        // 对端正持有这一张：跳过本轮，下一拍再写
        return -1;
    }
    context->CopyResource(m_impl->proxies[next].Get(), source);
    mutex->ReleaseSync(0);
    m_impl->index = next;
    return next;
}

ID3D11Texture2D* BackdropTextureRing::texture(qint32 index) const
{
    // textures 与 proxies 必须一一对应：环重建后 proxies 为空，只按 textures 数量判断会越界
    if (index < 0 || index >= static_cast<qint32>(m_impl->textures.size()) ||
        m_impl->proxies.size() != m_impl->textures.size())
    {
        return nullptr;
    }
    return m_impl->proxies[static_cast<size_t>(index)].Get();
}

qint32 BackdropTextureRing::advance()
{
    if (m_impl->textures.empty())
    {
        return -1;
    }
    m_impl->index =
        wallpaper::nextRingIndex(m_impl->index, static_cast<qint32>(m_impl->textures.size()));
    return m_impl->index;
}

qint32 BackdropTextureRing::currentIndex() const
{
    return m_impl->index;
}

void BackdropTextureRing::publish(qint32 index)
{
    if (index < 0 || index >= static_cast<qint32>(m_impl->textures.size()))
    {
        return;
    }
    m_impl->index = index;
}

bool BackdropTextureRing::acquireForWrite(qint32 index)
{
    if (index < 0 || index >= static_cast<qint32>(m_impl->textures.size()))
    {
        return false;
    }
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
    if (FAILED(m_impl->textures[static_cast<size_t>(index)].As(&mutex)))
    {
        return false;
    }
    // WAIT_TIMEOUT 是成功码，只能用「是否 S_OK / WAIT_ABANDONED」判断拿没拿到锁
    const HRESULT acquired = mutex->AcquireSync(0, 0);
    return acquired == S_OK || acquired == WAIT_ABANDONED;
}

void BackdropTextureRing::releaseAfterWrite(qint32 index)
{
    if (index < 0 || index >= static_cast<qint32>(m_impl->textures.size()))
    {
        return;
    }
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
    if (SUCCEEDED(m_impl->textures[static_cast<size_t>(index)].As(&mutex)))
    {
        mutex->ReleaseSync(0);
    }
}

std::vector<void*> BackdropTextureRing::duplicateHandlesInto(void* targetProcess) const
{
    std::vector<void*> duplicated;
    if (targetProcess == nullptr)
    {
        return duplicated;
    }
    // 出帧线程可能正在重建环：先复制一份句柄快照，再在锁外做 DuplicateHandle
    std::vector<HANDLE> snapshot;
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        snapshot = m_impl->handles;
    }
    if (snapshot.empty())
    {
        return duplicated;
    }
    for (HANDLE handle : snapshot)
    {
        HANDLE copy = nullptr;
        if (DuplicateHandle(GetCurrentProcess(), handle, static_cast<HANDLE>(targetProcess), &copy,
                            0, FALSE, DUPLICATE_SAME_ACCESS) == 0)
        {
            // 这一批不完整，不会交给目标进程：把已经复制过去的那几个在目标进程里关掉，
            // 否则它们会一直占着目标进程的句柄表直到对端退出
            qCWarning(lcRing) << "DuplicateHandle failed" << GetLastError() << "rolling back"
                              << duplicated.size();
            closeRemoteHandles(static_cast<HANDLE>(targetProcess), duplicated);
            return {};
        }
        duplicated.push_back(copy);
    }
    return duplicated;
}

void* BackdropTextureRing::sharedHandle(qint32 index) const
{
    if (index < 0 || index >= static_cast<qint32>(m_impl->handles.size()))
    {
        return nullptr;
    }
    return m_impl->handles[static_cast<size_t>(index)];
}

void BackdropTextureRing::destroy()
{
    m_impl->release();
}
}  // namespace my_dock::wallpaperhost
