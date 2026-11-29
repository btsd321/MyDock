/**
 * @file   PowerStatus.hpp
 * @brief  电源状态：电量、交流电、充电状态与剩余时间，以及 WM_POWERBROADCAST 变更通知。
 *
 * @details
 * `battery` 小部件的数据来源（契约 [docs/widget-host.md] §7）：
 * - `queryPowerStatus()` 同步读一次 `GetSystemPowerStatus`，只读、无副作用；
 * - `mapSystemPowerStatus()` 把原始结果的哨兵值换算成界面友好的采样，
 *   是**不碰任何 API 的纯函数**，因此未知 / 无电池 / 充电中这些分支都能用构造输入确定性单测；
 * - `PowerStatusWatcher` 装一个原生事件过滤器监听 `WM_POWERBROADCAST`（插拔电源、电量跳变、
 *   睡眠唤醒、电量告警都会触发），收到后重新采样并发 `changed()`。
 *
 * 契约 §7 要求「30 秒刷新 + 收到 WM_POWERBROADCAST 立即刷新」：
 * 30 秒的定时器由小部件自己用 `WidgetContext::setInterval()` 注册，
 * 这里只提供一次性查询与事件驱动的变更通知，不内建定时器。
 *
 * @note
 * - `secondsRemaining` 只在「有正数剩余时间且不在充电」时才有效，其余情况一律 -1；
 *   `percent` 未知时为 -1。
 * - 没有电池（台式机）时 `hasBattery` 为 false、`percent` 与 `secondsRemaining` 为 -1，
 *   界面应显示「已接通电源」而不是 0%。
 * - 所有函数与信号都只在 GUI 线程使用；`changed()` 在同一线程内直接发出。
 *
 * @warning 本模块只读电源状态，不调用任何会改变系统状态的 API（不睡眠、不休眠、不关机）。
 */
#pragma once

#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief 一次电源状态采样。
 */
struct PowerStatusSample
{
    bool hasBattery{false};       ///< 是否有电池；台式机为 false
    bool acOnline{true};          ///< 是否接通交流电；未知与无电池时都归一为 true
    bool charging{false};         ///< 是否正在充电；无电池时恒为 false
    qint32 percent{-1};           ///< 电量百分比 0–100；未知或无电池时为 -1
    qint32 secondsRemaining{-1};  ///< 剩余可放电秒数；未知、为 0、充电中或无电池时为 -1
};

/**
 * @brief `GetSystemPowerStatus` 结果的镜像结构。
 *
 * @details
 * 字段与 Win32 的 `SYSTEM_POWER_STATUS` 一一对应，但用本项目的基础类型。
 * 这样 `mapSystemPowerStatus()` 的输入可以自己构造，纯逻辑可以确定性单测，
 * 头文件也不必把 windows.h 带进来（Win32 类型不进入上层模块的编译单元）。
 */
struct SystemPowerStatus
{
    quint8 acLineStatus{255};             ///< 0 未接通、1 已接通、255 未知
    quint8 batteryFlag{255};              ///< 1 高、2 低、4 严重、8 充电中、128 无电池、255 未知
    quint8 batteryLifePercent{255};       ///< 电量百分比 0–100，255 未知
    quint8 systemStatusFlag{0};           ///< 省电状态标志，本模块不使用
    quint32 batteryLifeTime{0xFFFFFFFF};  ///< 剩余可放电秒数，0xFFFFFFFF 未知
    quint32 batteryFullLifeTime{0xFFFFFFFF};  ///< 满电可用秒数，本模块不使用
};

/**
 * @brief 把 `GetSystemPowerStatus` 的原始结果换算成界面友好的采样。
 * @param status 原始状态，哨兵值原样传入（0xFFFFFFFF、255 等）。
 * @return 归一化后的采样；所有「未知」语义统一成 -1，无电池时电量与剩余时间都清零。
 * @note 纯函数：不调用任何 API、不依赖宿主硬件，可确定性单测。
 */
PowerStatusSample mapSystemPowerStatus(const SystemPowerStatus& status);

/**
 * @brief 同步查询一次电源状态。
 * @return 采样结果；`GetSystemPowerStatus` 失败时按「全字段未知」返回（无电池 + 接通交流电），
 *         并记一条警告。
 * @note 只读调用，单次耗时在微秒级，可以在 GUI 线程直接调用。
 */
PowerStatusSample queryPowerStatus();

/**
 * @brief 电源状态监听器：把 `WM_POWERBROADCAST` 转成一次重新采样 + 信号。
 *
 * @note 用法：构造后调用 `start()` 安装原生事件过滤器，析构时自动卸载；
 *       未 `start()` 时对象只是一个持有最近一次采样的容器。
 */
class PowerStatusWatcher : public QObject, public QAbstractNativeEventFilter
{
    Q_OBJECT

public:
    /**
     * @brief 构造监听器并采样一次初始状态。
     * @param parent 父对象。
     */
    explicit PowerStatusWatcher(QObject* parent = nullptr);

    /**
     * @brief 析构时卸载原生事件过滤器。
     */
    ~PowerStatusWatcher() override;

    Q_DISABLE_COPY(PowerStatusWatcher)

    /**
     * @brief 安装原生事件过滤器并重新采样一次。
     * @param error 可选错误输出。
     * @return 安装成功返回 true；没有 `QCoreApplication` 实例时返回 false 并记警告。
     * @note 重复调用是幂等的；安装后**不会**立刻发 `changed()`，调用方自己读 `status()` 画首帧。
     */
    bool start(QString* error = nullptr);

    /**
     * @brief 卸载原生事件过滤器。
     * @note 可重复调用；返回后不会再发 `changed()`——已经排进事件队列但还没送达的通知
     *       会在投递点被丢弃（投递时复查监听状态），因此不存在「stop() 之后还收到一条」。
     */
    void stop();

    /**
     * @brief 是否已开始监听。
     * @return 已安装事件过滤器返回 true。
     */
    bool isActive() const;

    /**
     * @brief 最近一次采样结果。
     * @return 电源状态副本。
     */
    PowerStatusSample status() const;

signals:
    /**
     * @brief 收到 `WM_POWERBROADCAST` 并重新采样后发出。
     * @param status 最新电源状态。
     * @note 每收到一条广播就发一次，即使数值没有变化（电源事件本身很稀疏）。
     *       信号用 Qt::QueuedConnection 投递（不在原生事件过滤器里同步发），
     *       因此槽里可以安全地调用 stop() 或 deleteLater()。
     */
    void changed(const PowerStatusSample& status);

protected:
    /**
     * @brief 原生事件过滤器：只认 `WM_POWERBROADCAST`，其余消息原样放行。
     * @param eventType 事件类型，Windows 上为 `windows_generic_MSG`。
     * @param message 指向 `MSG` 的指针。
     * @param result 消息处理结果，本过滤器不改写。
     * @return 恒为 false（不吞消息）。
     */
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    /**
     * @brief 重新采样并发出 `changed()`。
     */
    void refresh();

    PowerStatusSample m_status;  ///< 最近一次采样结果
    bool m_active{false};        ///< 是否已安装原生事件过滤器
};
}  // namespace my_dock::win

// 队列连接需要元类型支持：小部件在 GUI 线程接收，跨线程场景由调用方决定是否用队列
Q_DECLARE_METATYPE(my_dock::win::PowerStatusSample)
