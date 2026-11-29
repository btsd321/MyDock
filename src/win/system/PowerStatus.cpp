/**
 * @file    PowerStatus.cpp
 * @brief  电源状态采样与 WM_POWERBROADCAST 监听的 Win32 实现。
 *
 * @details
 * `GetSystemPowerStatus` 的字段大量用哨兵值表达「未知」，换算规则集中在本文件的
 * `mapSystemPowerStatus()` 里（纯函数，不碰 API），`queryPowerStatus()` 只负责
 * 调一次 API、把字段原样拷进镜像结构再委托给它。这样「无电池 / 未知 / 充电中 /
 * 剩余时间为 0」这些分支都能用构造输入确定性单测，不用依赖宿主有没有电池。
 *
 * 哨兵值对照（Windows 文档）：
 * - `BatteryFlag`：128 = 无系统电池，255 = 未知，8 = 正在充电（可与高低电量位叠加）；
 * - `BatteryLifePercent`：255 = 未知；
 * - `BatteryLifeTime`：0xFFFFFFFF = 未知；
 * - `ACLineStatus`：0 未接通、1 已接通、255 未知。
 *
 * 事件侧用 `QAbstractNativeEventFilter`：Qt 在 Windows 上的事件类型是 `windows_generic_MSG`，
 * 自带 `MSG`，只比较 `message` 字段即可。返回 false 表示不吞消息，
 * Qt 与其他过滤器仍然能收到它。
 *
 * @note `WM_POWERBROADCAST` 的 wParam（PBT_* 事件码）全部按「重新采样一次」处理：
 *       逐条区分只增加分支，而对界面来说结果都一样——显示最新的电源状态。
 *
 * @warning 这里只读状态，绝不调用 SetSuspendState / ExitWindowsEx 之类会改变系统状态的 API。
 */
#include <QByteArray>
#include <QCoreApplication>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QString>

#include "win/system/PowerStatus.hpp"

// clang-format off
// windows.h 不能被 clang-format 重排到 Qt 头文件之前
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcPower, "mydock.win.power")

namespace
{
/// `BatteryFlag` 的「无系统电池」位：只有这一位能确定「没有电池」。
constexpr quint8 kBatteryFlagNoBattery = 128;
/// `BatteryFlag` 的「正在充电」位。
constexpr quint8 kBatteryFlagCharging = 8;
/// `BatteryFlag` 的「未知」值。
constexpr quint8 kBatteryFlagUnknown = 255;
/// `BatteryLifePercent` 的「未知」哨兵值。
constexpr quint8 kBatteryPercentUnknown = 255;
/// 电量百分比的合法上界。
constexpr quint8 kBatteryPercentMax = 100;
/// `BatteryLifeTime` 的「未知」哨兵值（DWORD 全 1）。
constexpr quint32 kBatterySecondsUnknown = 0xFFFFFFFF;
/// 剩余秒数写进 `qint32` 前的上界：超过它是脏数据，按未知处理。
constexpr quint32 kBatterySecondsMax = 0x7FFFFFFF;

/**
 * @brief 把 Win32 的原始结构拷进本项目的镜像结构。
 * @param status `GetSystemPowerStatus` 填好的原始结构。
 * @return 字段一一对应的镜像。
 */
SystemPowerStatus toMirror(const SYSTEM_POWER_STATUS& status)
{
    SystemPowerStatus mirror;
    mirror.acLineStatus = status.ACLineStatus;
    mirror.batteryFlag = status.BatteryFlag;
    mirror.batteryLifePercent = status.BatteryLifePercent;
    mirror.systemStatusFlag = status.SystemStatusFlag;
    mirror.batteryLifeTime = status.BatteryLifeTime;
    mirror.batteryFullLifeTime = status.BatteryFullLifeTime;
    return mirror;
}
}  // namespace

PowerStatusSample mapSystemPowerStatus(const SystemPowerStatus& status)
{
    PowerStatusSample sample;

    const bool flagUnknown = status.batteryFlag == kBatteryFlagUnknown;
    const bool percentKnown = status.batteryLifePercent != kBatteryPercentUnknown &&
                              status.batteryLifePercent <= kBatteryPercentMax;

    // ACLineStatus：0 未接通、1 已接通、255 未知；未知按接通处理，避免误显示「电池供电」
    sample.acOnline = status.acLineStatus != 0;

    // 只有 128（无系统电池）能确定没有电池。255（未知）时若电量百分比已知，
    // 说明确实存在电池，照常保留电量，不因为标志位未知就把整条状态降级清零。
    const bool noBattery = !flagUnknown && (status.batteryFlag & kBatteryFlagNoBattery) != 0;
    sample.hasBattery = !noBattery && (!flagUnknown || percentKnown);
    sample.charging = !flagUnknown && (status.batteryFlag & kBatteryFlagCharging) != 0;

    if (sample.hasBattery && percentKnown)
    {
        sample.percent = static_cast<qint32>(status.batteryLifePercent);
    }

    // 剩余时间只在「不充电 + 正数 + 不是哨兵」时可信：0 与 0xFFFFFFFF 都表示不可用
    if (sample.hasBattery && !sample.charging && status.batteryLifeTime != kBatterySecondsUnknown &&
        status.batteryLifeTime > 0 && status.batteryLifeTime <= kBatterySecondsMax)
    {
        sample.secondsRemaining = static_cast<qint32>(status.batteryLifeTime);
    }

    // 没有电池时整条状态归一成「已接通电源、不充电、电量与剩余时间未知」：
    // 否则像 BatteryFlag = 128 | 8 这种脏组合会得到「无电池 + 正在充电」的矛盾结果
    if (!sample.hasBattery)
    {
        sample.acOnline = true;
        sample.charging = false;
        sample.percent = -1;
        sample.secondsRemaining = -1;
    }

    return sample;
}

PowerStatusSample queryPowerStatus()
{
    SYSTEM_POWER_STATUS status{};
    if (GetSystemPowerStatus(&status) == 0)
    {
        qCWarning(lcPower) << "GetSystemPowerStatus 调用失败，电源状态按未知处理";
        // 默认镜像就是「全字段未知」：无电池 + 接通交流电，界面显示「已接通电源」
        return mapSystemPowerStatus(SystemPowerStatus{});
    }
    return mapSystemPowerStatus(toMirror(status));
}

PowerStatusWatcher::PowerStatusWatcher(QObject* parent) : QObject(parent)
{
    // 队列连接需要元类型；提前注册一次，调用方不必自己记住
    qRegisterMetaType<PowerStatusSample>("my_dock::win::PowerStatusSample");
    m_status = queryPowerStatus();
}

PowerStatusWatcher::~PowerStatusWatcher()
{
    stop();
}

bool PowerStatusWatcher::start(QString* error)
{
    if (m_active)
    {
        return true;
    }

    QCoreApplication* application = QCoreApplication::instance();
    if (application == nullptr)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("没有 QCoreApplication 实例，无法监听电源状态变化");
        }
        qCWarning(lcPower) << "PowerStatusWatcher::start 找不到 QCoreApplication，监听未启动";
        return false;
    }

    application->installNativeEventFilter(this);
    m_status = queryPowerStatus();
    m_active = true;
    qCInfo(lcPower) << "开始监听电源状态变化（WM_POWERBROADCAST）";
    return true;
}

void PowerStatusWatcher::stop()
{
    if (!m_active)
    {
        return;
    }

    // 应用可能已经在析构（QCoreApplication::instance() 返回空），此时不必也不该卸载
    if (QCoreApplication* application = QCoreApplication::instance())
    {
        application->removeNativeEventFilter(this);
    }
    m_active = false;
}

bool PowerStatusWatcher::isActive() const
{
    return m_active;
}

PowerStatusSample PowerStatusWatcher::status() const
{
    return m_status;
}

bool PowerStatusWatcher::nativeEventFilter(const QByteArray& eventType, void* message,
                                           qintptr* result)
{
    Q_UNUSED(result)
    // 只处理发送到本进程窗口的消息；windows_dispatcher_MSG 来自系统级消息队列，
    // 电源广播不会走那条路径
    if (!m_active || message == nullptr || eventType != QByteArrayLiteral("windows_generic_MSG"))
    {
        return false;
    }

    const MSG* msg = static_cast<const MSG*>(message);
    if (msg->message != WM_POWERBROADCAST)
    {
        return false;
    }

    refresh();
    // 不吞消息：Qt 的默认处理与其他过滤器仍然需要看到它
    return false;
}

void PowerStatusWatcher::refresh()
{
    m_status = queryPowerStatus();
    // 排队送达而不是在原生事件过滤器里同步发信号：过滤器运行在消息分发路径上，
    // 槽里一旦 stop() / deleteLater() 就会在过滤器还没返回时拆掉自身，
    // 用队列投递让槽总是发生在事件循环的下一轮，槽里可以安全地做这些事。
    const PowerStatusSample status = m_status;
    QMetaObject::invokeMethod(
        this,
        [this, status]()
        {
            // 已排队的通知不会因为 stop() 被撤销，所以在投递点再确认一次是否仍在监听：
            // 否则 stop() 返回后仍可能收到 changed()，与头文件的契约不符
            if (!m_active)
            {
                return;
            }
            emit changed(status);
        },
        Qt::QueuedConnection);
}
}  // namespace my_dock::win
