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

    /// @brief 关闭宿主回调（放弃线程或宿主析构时调用）：不再发 tick / failed，
    ///        退出时也不再回写宿主的线程指针。
    void disableEmit()
    {
        m_emitEnabled.store(false);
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
     * @note 退出前把宿主的线程指针摘掉：自行结束（失败）与正常停止都走这里，宿主不会继续
     *       持有一个已结束、正等待 deleteLater 的对象。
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
                if (m_emitEnabled.load())
                {
                    emit m_owner->failed();
                }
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
                    if (m_emitEnabled.load())
                    {
                        emit m_owner->failed();
                    }
                    break;
                }
            }
            else
            {
                fastReturns = 0;
            }
            ++boundary;
            if ((boundary % m_periods.load()) == 0 && m_emitEnabled.load())
            {
                emit m_owner->tick();
            }
        }
        // 宿主已经放弃本线程（stop() 超时）时不能再回调它：对象可能已被销毁。
        // 放弃路径在 stop() 里已经把指针摘成 nullptr，这里不补也不会留下悬空指针
        if (m_emitEnabled.load())
        {
            m_owner->clearWorker(this);
        }
    }

private:
    CompositionTicker* m_owner{nullptr};  ///< 信号宿主（正常停止期间有效；放弃后不再回调）
    std::atomic<bool> m_running{false};   ///< 是否继续循环
    std::atomic<qint32> m_periods{1};     ///< 每几个合成发一次 tick
    /// 是否还允许回调宿主（tick / failed 与退出时清理线程指针）；放弃线程后关闭
    std::atomic<bool> m_emitEnabled{true};
};

/**
 * @brief 构造节拍器：不创建线程，首次 start() 时才创建。
 * @param parent 父对象。
 */
CompositionTicker::CompositionTicker(QObject* parent) : QObject(parent)
{
}

/// @brief 析构：尝试停止并 join 节拍线程；超时则摘除线程对象并放弃（由其自行结束与被回收）。
CompositionTicker::~CompositionTicker()
{
    stop();
}

/**
 * @brief 启动节拍线程；已在运行时只更新节流参数。
 * @param periodsPerTick 每经过几个合成发一次 `tick()`（至少 1）。
 */
void CompositionTicker::start(qint32 periodsPerTick)
{
    Worker* worker = m_worker.load();
    if (worker == nullptr)
    {
        worker = new Worker(this);
        m_worker.store(worker);
        // 线程结束时自删：正常停止与「超时摘除后放弃」两条路径都不会留下泄漏的 QThread。
        // 线程指针由 Worker::run() 在退出前摘掉，因此 deleteLater 不会留下悬空指针
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    }
    worker->setPeriodsPerTick(periodsPerTick);
    if (worker->isRunning())
    {
        return;
    }
    worker->requestStart();
    worker->start();
}

/**
 * @brief 尝试停止并 join 节拍线程；3 秒内没结束就摘除线程对象并放弃，不再向宿主投递。
 */
void CompositionTicker::stop()
{
    Worker* const worker = m_worker.exchange(nullptr);
    if (worker == nullptr)
    {
        // 线程已经自行结束（DwmFlush 失败 / 合成未被驱动）：指针由 run() 摘掉，
        // 对象正等待 finished→deleteLater 回收，这里不需要（也不能）再操作它
        return;
    }
    worker->requestStop();
    // 不能 terminate（可能在持有 CRT / Qt 锁时被杀），也不能无限等待（DwmFlush 卡在显示模式
    // 切换里会让 GUI 线程一起挂住）。正常情况最多等一次合成；超时就先掐掉信号管道、
    // 再把线程对象从本对象上摘下来放弃：运行中的 QThread 不能被析构。
    if (worker->wait(3000))
    {
        worker->deleteLater();
        return;
    }
    qCWarning(lcTicker) << "vsync thread did not stop in 3s, abandoning it";
    worker->disableEmit();
    worker->setParent(nullptr);
}

/// @brief 节拍线程是否在运行。
bool CompositionTicker::isRunning() const
{
    Worker* const worker = m_worker.load();
    return worker != nullptr && worker->isRunning();
}

/**
 * @brief 摘掉已结束线程的指针（由 Worker::run() 在退出前调用）。
 * @param worker 退出的线程对象。
 */
void CompositionTicker::clearWorker(Worker* worker)
{
    Worker* expected = worker;
    (void)m_worker.compare_exchange_strong(expected, nullptr);
}
}  // namespace my_dock::ui
