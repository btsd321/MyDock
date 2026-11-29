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
/// 窗口类名缓冲区长度（GetClassName 上限为 256）。
constexpr qint32 kClassNameLength = 256;
/// 窗口标题缓冲区长度：只用于展示，截断无害。
constexpr qint32 kTitleLength = 512;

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

/**
 * @brief 采集判定所需的窗口属性。
 * @param hwnd 顶层窗口。
 * @param title 输出窗口标题。
 * @return 窗口属性。
 */
core::WindowTraits collectTraits(HWND hwnd, QString* title)
{
    core::WindowTraits traits;
    traits.visible = IsWindowVisible(hwnd) != 0;
    if (!traits.visible)
    {
        return traits;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))))
    {
        traits.cloaked = cloaked != 0;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    traits.toolWindow = (exStyle & WS_EX_TOOLWINDOW) != 0;
    traits.appWindow = (exStyle & WS_EX_APPWINDOW) != 0;
    traits.noActivate = (exStyle & WS_EX_NOACTIVATE) != 0;
    traits.hasOwner = GetWindow(hwnd, GW_OWNER) != nullptr;

    std::array<wchar_t, kTitleLength> titleBuffer{};
    const qint32 titleLength = GetWindowTextW(hwnd, titleBuffer.data(), kTitleLength);
    traits.hasTitle = titleLength > 0;
    if (title != nullptr && titleLength > 0)
    {
        *title = QString::fromWCharArray(titleBuffer.data(), titleLength);
    }

    std::array<wchar_t, kClassNameLength> classBuffer{};
    const qint32 classLength = GetClassNameW(hwnd, classBuffer.data(), kClassNameLength);
    if (classLength > 0)
    {
        traits.className = QString::fromWCharArray(classBuffer.data(), classLength);
    }
    return traits;
}

/**
 * @brief 查询进程映像路径。
 * @param pid 进程标识。
 * @return 原生路径；无权限或进程已退出时返回空串。
 */
QString queryProcessPath(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr)
    {
        return {};
    }

    // 长路径（\\?\ 前缀）可能超过 MAX_PATH，留足余量
    std::array<wchar_t, 4 * MAX_PATH> buffer{};
    DWORD size = static_cast<DWORD>(buffer.size());
    QString path;
    if (QueryFullProcessImageNameW(process, 0, buffer.data(), &size) != 0)
    {
        path = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(size));
    }
    CloseHandle(process);
    return path;
}

/**
 * @brief EnumWindows 回调的上下文。
 */
struct EnumContext
{
    RunningSnapshot* snapshot{nullptr};  ///< 输出快照
    QHash<DWORD, QString> pathCache;     ///< 本次枚举内的 pid → 路径键缓存
    DWORD selfPid{0};                    ///< 本进程 pid，排除 dock 自己的窗口
};

/**
 * @brief EnumWindows 回调：过滤并收集可切换窗口。
 * @param hwnd 顶层窗口。
 * @param lParam EnumContext 指针。
 * @return 继续枚举返回 TRUE。
 */
BOOL CALLBACK enumWindowProc(HWND hwnd, LPARAM lParam)
{
    auto* context = reinterpret_cast<EnumContext*>(lParam);

    QString title;
    if (!core::isSwitchableWindow(collectTraits(hwnd, &title)))
    {
        return TRUE;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == context->selfPid)
    {
        return TRUE;
    }

    auto cached = context->pathCache.constFind(pid);
    if (cached == context->pathCache.constEnd())
    {
        cached = context->pathCache.insert(pid, core::processPathKey(queryProcessPath(pid)));
    }
    const QString& pathKey = cached.value();
    if (pathKey.isEmpty())
    {
        return TRUE;
    }

    RunningWindow window;
    window.handle = reinterpret_cast<quintptr>(hwnd);
    window.pathKey = pathKey;
    window.title = title;
    context->snapshot->windows.append(window);
    context->snapshot->pathKeys.insert(pathKey);
    context->snapshot->nameKeys.insert(core::processNameKey(pathKey));
    return TRUE;
}
}  // namespace

bool RunningSnapshot::sameProcesses(const RunningSnapshot& other) const
{
    return pathKeys == other.pathKeys;
}

RunningSnapshot enumerateRunningWindows()
{
    RunningSnapshot snapshot;
    EnumContext context;
    context.snapshot = &snapshot;
    context.selfPid = GetCurrentProcessId();
    EnumWindows(&enumWindowProc, reinterpret_cast<LPARAM>(&context));
    return snapshot;
}

bool activateWindow(quintptr handle, QString* error)
{
    const HWND hwnd = reinterpret_cast<HWND>(handle);
    if (hwnd == nullptr)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("窗口句柄为空");
        }
        return false;
    }
    if (IsWindow(hwnd) == 0)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("窗口已销毁");
        }
        return false;
    }

    // 最小化时先恢复再置前：对已最小化的窗口直接 SetForegroundWindow 只会让任务栏
    // 闪一下，窗口仍旧缩在任务栏里。
    // 用 ShowWindowAsync 而不是 ShowWindow：同步版要等目标进程处理完消息才返回，
    // 用户想切过去的往往正是「未响应」的应用，dock 主线程会被一起冻住。
    // 返回值只表示「请求是否投递成功」，不代表窗口已经恢复，因此不拿它判错
    const bool wasIconic = IsIconic(hwnd) != 0;
    if (wasIconic)
    {
        ShowWindowAsync(hwnd, SW_RESTORE);
    }

    // 判据要按「窗口当时是否最小化」分开：
    // - 已投递 SW_RESTORE 的窗口：恢复请求本身就会激活它，而 SetForegroundWindow 在
    //   异步恢复生效前可能被拒；这里返回 true，避免「窗口其实恢复了、日志却报失败」。
    //   投递成功不等于目标一定处理（卡死的进程不会恢复），这种极限情况无法在 GUI 线程
    //   等待，交给调用方按界面现象判断。
    // - 普通窗口：SetForegroundWindow 是唯一判据，被前台锁定拒绝时如实返回 false。
    if (SetForegroundWindow(hwnd) != 0)
    {
        return true;
    }
    if (wasIconic)
    {
        return true;
    }
    if (error != nullptr)
    {
        *error = QStringLiteral("SetForegroundWindow 被系统拒绝（前台窗口锁定或窗口不可见）");
    }
    return false;
}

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
