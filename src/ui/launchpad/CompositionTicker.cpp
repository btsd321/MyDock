/**
 * @file   CompositionTicker.cpp
 * @brief  CompositionTicker 的实现：DwmFlush 循环 + 线程管理。
 */
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QThread>

#include "ui/launchpad/CompositionTicker.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <dwmapi.h>
#include <windows.h>

namespace my_dock::ui
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcTicker, "mydock.launchpad.vsync")
}  // namespace

/**
 * @brief 节拍工作线程：循环等待一次桌面合成，然后通知 GUI 线程。
 */
class CompositionTicker::Worker final : public QThread
{
public:
    explicit Worker(CompositionTicker* owner) : m_owner(owner)
    {
        setObjectName(QStringLiteral("launchpad-vsync"));
    }

    /// @brief 请求停止：`DwmFlush()` 最多再等一次合成就返回。
    void requestStop()
    {
        m_running.store(false);
    }

    /// @brief 设置「每几个合成发一次 tick」。
    void setPeriodsPerTick(qint32 periods)
    {
        m_periods.store(qMax<qint32>(1, periods));
    }

protected:
    void run() override
    {
        m_running.store(true);
        qint32 boundary = 0;
        while (m_running.load())
        {
            const HRESULT hr = ::DwmFlush();
            if (FAILED(hr))
            {
                qCWarning(lcTicker).noquote()
                    << "DwmFlush failed, falling back to timer pacing:" << static_cast<qint64>(hr);
                emit m_owner->failed();
                break;
            }
            ++boundary;
            if ((boundary % m_periods.load()) == 0)
            {
                emit m_owner->tick();
            }
        }
    }

private:
    CompositionTicker* m_owner{nullptr};  ///< 信号宿主（生命周期由宿主保证）
    std::atomic<bool> m_running{false};   ///< 是否继续循环
    std::atomic<qint32> m_periods{1};     ///< 每几个合成发一次 tick
};

CompositionTicker::CompositionTicker(QObject* parent) : QObject(parent)
{
}

CompositionTicker::~CompositionTicker()
{
    stop();
}

void CompositionTicker::start(qint32 periodsPerTick)
{
    if (m_worker == nullptr)
    {
        m_worker = new Worker(this);
    }
    m_worker->setPeriodsPerTick(periodsPerTick);
    if (m_worker->isRunning())
    {
        return;
    }
    m_worker->start();
}

void CompositionTicker::stop()
{
    if (m_worker == nullptr)
    {
        return;
    }
    m_worker->requestStop();
    if (!m_worker->wait(1000))
    {
        qCWarning(lcTicker) << "vsync thread did not stop in time";
    }
}

bool CompositionTicker::isRunning() const
{
    return m_worker != nullptr && m_worker->isRunning();
}
}  // namespace my_dock::ui
