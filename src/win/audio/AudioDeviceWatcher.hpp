/**
 * @file   AudioDeviceWatcher.hpp
 * @brief  默认渲染设备变化监听：把 IMMNotificationClient 包成一个 RAII 小类。
 *
 * @details
 * 只关心「默认 console 渲染设备换了」这一类事件：麦克风插拔、通信设备切换都不影响
 * loopback 采集，不该让频谱重启。回调来自 MMDevice 的系统线程，本类在回调里
 * **只置一个共享的原子标志**，真正关/开设备由采集线程下一轮轮询完成。
 *
 * @note
 * - 只在采集线程创建、注册、注销；`detach()` 可重复调用，析构时会自动调用。
 * - 重开标志用 `shared_ptr` 与调用方共享所有权：即使采集线程对象先消失，
 *   系统线程里 in-flight 的回调也只是写一块仍然有效的内存，不会 UAF。
 * - 本文件属于 `src/win/` 的内部实现，Win32 / COM 类型不会外泄到上层模块。
 */
#pragma once

#include <QAtomicInt>
#include <memory>

// clang-format off
// windows.h 必须先于 mmdeviceapi.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmdeviceapi.h>
// clang-format on

namespace my_dock::win
{
/**
 * @brief 默认渲染设备变化监听器。
 */
class AudioDeviceWatcher
{
public:
    /**
     * @brief 构造未注册的监听器。
     * @param reopenRequested 与采集线程共享的「重开设备」标志。
     */
    explicit AudioDeviceWatcher(std::shared_ptr<QAtomicInt> reopenRequested);

    /**
     * @brief 析构时自动注销。
     */
    ~AudioDeviceWatcher();

    Q_DISABLE_COPY(AudioDeviceWatcher)

    /**
     * @brief 把回调对象注册到设备枚举器。
     * @param enumerator 设备枚举器，必须非空且在本对象生命周期内有效。
     * @return 注册成功返回 true；失败返回 false（调用方只记警告，采集照常进行）。
     */
    bool attach(IMMDeviceEnumerator* enumerator);

    /**
     * @brief 从枚举器注销回调对象。
     * @note 可重复调用；未注册时无操作。
     */
    void detach();

private:
    struct Impl;                   ///< 回调对象与注册状态（见 AudioDeviceWatcher.cpp）
    std::unique_ptr<Impl> m_impl;  ///< 实现细节
};
}  // namespace my_dock::win
