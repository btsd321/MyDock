/**
 * @file   CompositionTicker.cpp
 * @brief  CompositionTicker 的实现：DwmFlush 循环 + 线程管理。
 */
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QThread>

#include "ui/launchpad/CompositionTicker.hpp"

// clang-format off
// windows.h 必须先于 dwmapi.h（dwmapi.h 依赖 HWND / HRESULT 等基础类型），
// 且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>
// clang-format on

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

    /// @brief 启动前先把运行标志置位（避免 start()/stop() 竞争时被 run() 重新武装）。
    void requestStart()
    {
        m_running.store(true);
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
    /**
     * @brief 节拍循环：每次 `DwmFlush()` 返回后计数，每 N 次合成通知一次 GUI 线程。
     * @note 运行标志由 `requestStart()` 在 `QThread::start()` 之前置位，这里不再重复置位 ——
     *       否则「start 之后立刻 stop」会被 run() 覆盖成继续运行。
     * @note `DwmFlush()` 在合成未真正驱动时可能立即返回：连续多次「快得离谱」就判定节拍不可用。
     */
    void run() override
    {
        qint32 boundary = 0;
        qint32 fastReturns = 0;
        QElapsedTimer clock;
        clock.start();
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
            // 连续 16 次以上都不到 1ms 就认为合成没在推进（远程会话 / 合成被禁用）：
            // 否则这个循环会变成满核空转，并往 GUI 线程灌 tick
            if (clock.restart() < 1)
            {
                if (++fastReturns > 16)
                {
                    qCWarning(lcTicker)
                        << "DwmFlush returns immediately, composition is not driven";
                    emit m_owner->failed();
                    break;
                }
            }
            else
            {
                fastReturns = 0;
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

/// @brief 析构：先 join 节拍线程，避免销毁仍在运行的 QThread。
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
    m_worker->requestStart();
    m_worker->start();
}

void CompositionTicker::stop()
{
    if (m_worker == nullptr)
    {
        return;
    }
    m_worker->requestStop();
    // 必须 join：QThread 在仍运行时被析构会让进程直接 abort，而且它还会继续往半析构的
    // 宿主发信号。正常情况下 DwmFlush 最多再等一次合成就返回；真的卡住（显示模式切换、
    // 合成被挂起）时先 terminate，再**无上限**等待线程真正结束 —— 否则析构仍会撞上
    // 运行中的 QThread。
    if (!m_worker->wait(3000))
    {
        qCWarning(lcTicker) << "vsync thread did not stop in 3s, terminating";
        m_worker->terminate();
        m_worker->wait();
    }
}

bool CompositionTicker::isRunning() const
{
    return m_worker != nullptr && m_worker->isRunning();
}
}  // namespace my_dock::ui
