/**
 * @file   AudioDeviceWatcher.cpp
 * @brief  IMMNotificationClient 的实现与注册/注销。
 *
 * @details
 * 回调对象是一次性 COM 对象（引用计数归零自删），由 `ComPtr` 持有在 `Impl` 里。
 * 过滤规则：只有 `OnDefaultDeviceChanged` 且 `flow == eRender && role == eConsole`
 * 才置重开标志；`OnDeviceStateChanged` / `OnDeviceAdded` / `OnDeviceRemoved` 一律忽略，
 * 因为它们不区分数据流方向，插一支麦克风也会触发，重启频谱没有意义——
 * 真正需要重开的两种场景都有兜底：
 * - 默认渲染设备被换掉 → `OnDefaultDeviceChanged`；
 * - 当前设备被拔掉/禁用 → 采集接口返回 `AUDCLNT_E_DEVICE_INVALIDATED`，由采集循环重开。
 *
 * @note 回调来自 MMDevice 的系统线程，里面只做一次原子写入，不做任何 COM 调用、
 *       不碰互斥量，因此不会与采集线程互相阻塞。
 *
 * @warning `Release()` 归零时 `delete this` 是 COM 的标准约定，这里的裸 `delete`
 *          不是「Qt 父子树能管的对象」，不要改成 `deleteLater()`。
 */
#include <QAtomicInt>
#include <QLoggingCategory>
#include <atomic>
#include <memory>
#include <utility>

#include <wrl/client.h>

#include "win/audio/AudioDeviceWatcher.hpp"

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcAudioWatcher, "mydock.win.audio")

namespace
{
/**
 * @brief `IMMNotificationClient` 实现：默认渲染设备变化时置一个原子标志。
 */
class AudioDeviceNotificationClient final : public IMMNotificationClient
{
public:
    /**
     * @brief 构造回调对象。
     * @param reopenRequested 与采集线程共享的「重开设备」标志。
     */
    explicit AudioDeviceNotificationClient(std::shared_ptr<QAtomicInt> reopenRequested)
        : m_reopenRequested(std::move(reopenRequested))
    {
    }

    /**
     * @brief 查询接口。
     * @param riid 接口标识。
     * @param object 输出接口指针，失败时置空。
     * @return 支持 IUnknown / IMMNotificationClient 时返回 S_OK。
     */
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
    {
        if (object == nullptr)
        {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient))
        {
            *object = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    /**
     * @brief 增加引用计数。
     * @return 新的引用计数。
     */
    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(++m_refCount);
    }

    /**
     * @brief 减少引用计数，归零时自删。
     * @return 新的引用计数。
     */
    ULONG STDMETHODCALLTYPE Release() override
    {
        const quint32 remaining = --m_refCount;
        if (remaining == 0)
        {
            delete this;
        }
        return static_cast<ULONG>(remaining);
    }

    /**
     * @brief 设备状态变化：不区分数据流方向，忽略；由默认设备变化与采集错误路径兜底。
     * @return 固定 S_OK。
     */
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override
    {
        return S_OK;
    }

    /**
     * @brief 新设备接入：麦克风等采集设备也会触发，忽略。
     * @return 固定 S_OK。
     */
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override
    {
        return S_OK;
    }

    /**
     * @brief 设备移除：同上，由默认设备变化与采集错误路径兜底。
     * @return 固定 S_OK。
     */
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override
    {
        return S_OK;
    }

    /**
     * @brief 默认设备变化：只有渲染设备的 console 角色才影响 loopback，此时请求重开。
     * @param flow 数据流方向。
     * @param role 设备角色。
     * @return 固定 S_OK。
     */
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
    {
        if (flow == eRender && role == eConsole)
        {
            requestReopen();
        }
        return S_OK;
    }

    /**
     * @brief 设备属性变化（音量、名称等）：与频谱无关，忽略。
     * @return 固定 S_OK。
     */
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override
    {
        return S_OK;
    }

private:
    /**
     * @brief 置位「重开设备」标志。
     */
    void requestReopen()
    {
        if (m_reopenRequested)
        {
            m_reopenRequested->storeRelaxed(1);
        }
    }

    std::atomic<quint32> m_refCount{1};             ///< COM 引用计数
    std::shared_ptr<QAtomicInt> m_reopenRequested;  ///< 与采集线程共享的重开标志
};
}  // namespace

/**
 * @brief 监听器的实现：持有回调对象与注册状态。
 */
struct AudioDeviceWatcher::Impl
{
    /**
     * @brief 构造实现。
     * @param reopenRequested 与采集线程共享的重开标志。
     * @note 回调对象是 COM 引用计数对象（`Release` 归零自删），只能用 `ComPtr` 持有；
     *       不能换成 `std::shared_ptr`，否则它和被自删的对象会各删一次。
     */
    explicit Impl(std::shared_ptr<QAtomicInt> reopenRequested)
    {
        notification.Attach(new AudioDeviceNotificationClient(std::move(reopenRequested)));
    }

    Microsoft::WRL::ComPtr<IMMNotificationClient> notification;  ///< 回调对象
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;      ///< 已注册的枚举器
    bool attached{false};                                        ///< 是否已注册
};

AudioDeviceWatcher::AudioDeviceWatcher(std::shared_ptr<QAtomicInt> reopenRequested)
    : m_impl(std::make_unique<Impl>(std::move(reopenRequested)))
{
}

AudioDeviceWatcher::~AudioDeviceWatcher()
{
    detach();
}

bool AudioDeviceWatcher::attach(IMMDeviceEnumerator* enumerator)
{
    if (m_impl == nullptr || enumerator == nullptr)
    {
        return false;
    }
    detach();

    const HRESULT result =
        enumerator->RegisterEndpointNotificationCallback(m_impl->notification.Get());
    if (FAILED(result))
    {
        qCWarning(lcAudioWatcher) << "注册音频设备变化通知失败，切换输出设备后需要重启采集";
        return false;
    }
    m_impl->enumerator = enumerator;
    m_impl->attached = true;
    return true;
}

void AudioDeviceWatcher::detach()
{
    if (m_impl == nullptr || !m_impl->attached)
    {
        return;
    }

    m_impl->enumerator->UnregisterEndpointNotificationCallback(m_impl->notification.Get());
    m_impl->enumerator.Reset();
    m_impl->attached = false;
}
}  // namespace my_dock::win
