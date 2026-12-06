/**
 * @file   RunningApps.cpp
 * @brief  SetWinEventHook + EnumWindows 的运行中应用监听实现。
 *
 * @details
 * WinEvent 回调是普通 C 函数，拿不到 this；所有活动监听器登记在进程级列表里，
 * 回调收到窗口级事件后通知全部监听器去抖刷新。监听器只在 GUI 线程创建与销毁，
 * 回调也在 GUI 线程执行，因此列表不需要加锁。
 *
 * @note 只关心 idObject == OBJID_WINDOW 且 idChild == CHILDID_SELF 的事件，
 *       控件级事件（光标、按钮状态等）数量巨大，必须在回调第一行过滤掉。
 *
 * @warning 析构前必须 UnhookWinEvent 并从列表移除，否则回调会访问已销毁对象。
 */
#include <QHash>
#include <array>
#include <utility>

#include "core/RunningMatch.hpp"
#include "win/input/RunningApps.hpp"

// clang-format off
// windows.h 必须先于 dwmapi.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>
// clang-format on

namespace my_dock::win
{
namespace
{
/// 合并窗口事件的去抖间隔（毫秒）：启动一个应用会连续产生几十条事件。
constexpr qint32 kDebounceMs = 250;
/// 兜底轮询间隔（毫秒）：钩子丢事件时，最多这么久后运行指示会自我纠正。
constexpr qint32 kFallbackPollMs = 5000;

/**
 * @brief 当前活动的监听器列表（只在 GUI 线程访问）。
 * @return 列表引用。
 */
QList<RunningAppsMonitor*>& activeMonitors()
{
    static QList<RunningAppsMonitor*> monitors;
    return monitors;
}

/**
 * @brief WinEvent 回调：顶层窗口出现 / 消失 / 隐藏 / 换 DWM 隐藏状态时触发刷新。
 * @param hook 钩子句柄（未使用）。
 * @param event 事件号。
 * @param hwnd 事件窗口。
 * @param idObject 对象标识。
 * @param idChild 子对象标识。
 * @param thread 线程标识（未使用）。
 * @param time 时间戳（未使用）。
 */
void CALLBACK winEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject, LONG idChild,
                           DWORD thread, DWORD time)
{
    Q_UNUSED(hook)
    Q_UNUSED(event)
    Q_UNUSED(thread)
    Q_UNUSED(time)
    if (hwnd == nullptr || idObject != OBJID_WINDOW || idChild != CHILDID_SELF)
    {
        return;
    }
    // 子窗口事件与运行指示无关，只看顶层窗口。
    // 销毁事件是异步送达的，此时窗口往往已不存在、GetAncestor 返回空；不能据此丢弃，
    // 否则关闭应用后要等兜底轮询才熄灭指示点，所以已失效的句柄也触发刷新
    if (IsWindow(hwnd) != 0 && GetAncestor(hwnd, GA_ROOT) != hwnd)
    {
        return;
    }
    for (RunningAppsMonitor* monitor : std::as_const(activeMonitors()))
    {
        monitor->refresh();
    }
}
}  // namespace

RunningAppsMonitor::RunningAppsMonitor(QObject* parent) : QObject(parent)
{
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(kDebounceMs);
    connect(&m_debounce, &QTimer::timeout, this, &RunningAppsMonitor::rescan);

    m_fallback.setInterval(kFallbackPollMs);
    connect(&m_fallback, &QTimer::timeout, this, &RunningAppsMonitor::rescan);
}

RunningAppsMonitor::~RunningAppsMonitor()
{
    stop();
}

bool RunningAppsMonitor::start(QString* error)
{
    if (m_active)
    {
        return true;
    }

    // 两段事件区间：创建/销毁/显示/隐藏（0x8000-0x8003）与 DWM 隐藏/取消隐藏
    const std::array<std::pair<DWORD, DWORD>, 2> ranges = {{
        {EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE},
        {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED},
    }};
    for (const auto& range : ranges)
    {
        HWINEVENTHOOK hook = SetWinEventHook(range.first, range.second, nullptr, &winEventProc, 0,
                                             0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (hook != nullptr)
        {
            m_hooks.append(reinterpret_cast<quintptr>(hook));
        }
    }
    if (m_hooks.isEmpty() && error != nullptr)
    {
        *error = QStringLiteral("窗口事件钩子安装失败，运行指示仅靠轮询更新");
    }

    activeMonitors().append(this);
    m_active = true;
    m_fallback.start();
    // 首次枚举延迟到下一轮事件循环：start() 常在 DockWindow 构造函数中调用，
    // 同步 rescan() 会立即 emit processesChanged → update()，干扰首帧渲染
    QTimer::singleShot(0, this,
                       [this]()
                       {
                           rescan();
                       });
    return true;
}

void RunningAppsMonitor::stop()
{
    if (!m_active)
    {
        return;
    }

    for (const quintptr hook : std::as_const(m_hooks))
    {
        UnhookWinEvent(reinterpret_cast<HWINEVENTHOOK>(hook));
    }
    m_hooks.clear();
    activeMonitors().removeAll(this);
    m_debounce.stop();
    m_fallback.stop();
    m_active = false;
}

bool RunningAppsMonitor::isActive() const
{
    return m_active;
}

void RunningAppsMonitor::refresh()
{
    if (m_active && !m_debounce.isActive())
    {
        m_debounce.start();
    }
}

const RunningSnapshot& RunningAppsMonitor::snapshot() const
{
    return m_snapshot;
}

void RunningAppsMonitor::rescan()
{
    if (!m_active)
    {
        return;
    }

    RunningSnapshot next = enumerateRunningWindows();
    const bool changed = !m_hasSnapshot || !next.sameProcesses(m_snapshot);
    // 标题与句柄每次都更新（窗口预览需要最新列表），只有进程集合变化才通知重绘
    m_snapshot = std::move(next);
    m_hasSnapshot = true;
    if (changed)
    {
        emit processesChanged();
    }
}
}  // namespace my_dock::win
