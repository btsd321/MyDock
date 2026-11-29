/**
 * @file   AudioCallbackGuard.cpp
 * @brief  AudioCallbackGuard 的实现：在途回调计数、禁用与等待归零。
 *
 * @details
 * 三个原语都很短，但都必须严格配对：`tryBegin()` 与 `end()` 成对（由调用方在回调前后
 * 调），`disable()` 与 `waitForIdle()` 由 `stop()` 侧调用。计数归零时 `wakeAll()`，
 * 等待侧用绝对 deadline 循环，避免 `QWaitCondition` 的虚假唤醒导致提前返回。
 *
 * @note 与 WASAPI / COM 无关，可以在没有音频设备的机器上直接单测。
 *
 * @warning `end()` 对未配对的调用是安全的（计数不会减到负数），但那样守卫就失去意义，
 *          因此调用方必须保证 try/end 成对。
 */
#include <QDeadlineTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QWaitCondition>

#include "win/audio/AudioCallbackGuard.hpp"

namespace my_dock::win
{
bool AudioCallbackGuard::tryBegin()
{
    QMutexLocker locker(&m_mutex);
    if (!m_enabled)
    {
        return false;
    }
    ++m_inFlight;
    return true;
}

void AudioCallbackGuard::end()
{
    QMutexLocker locker(&m_mutex);
    if (m_inFlight > 0)
    {
        --m_inFlight;
    }
    if (m_inFlight == 0)
    {
        m_idle.wakeAll();
    }
}

void AudioCallbackGuard::disable()
{
    QMutexLocker locker(&m_mutex);
    m_enabled = false;
}

bool AudioCallbackGuard::waitForIdle(qint32 timeoutMs)
{
    QMutexLocker locker(&m_mutex);
    QDeadlineTimer deadline(timeoutMs);
    while (m_inFlight > 0 && !deadline.hasExpired())
    {
        m_idle.wait(&m_mutex, deadline);
    }
    return m_inFlight == 0;
}
}  // namespace my_dock::win
