/**
 * @file   RunningWindows.cpp
 * @brief  可切换窗口的枚举与前置：EnumWindows 采集 + SetForegroundWindow。
 *
 * @details
 * 这里的函数都是**无状态**的 Win32 封装（不依赖 QObject）：任何「点图标切到已有窗口」的
 * 调用方都能直接用，也便于在没有监控对象的测试里直接编进用例。
 * 按进程路径 / 条目目标找窗口的判定是纯逻辑（只读快照），与 `core::isTargetRunning()`
 * 使用同一套规则，运行指示与点击行为不会给出不一致的结果。
 *
 * @note 只在本进程的 GUI 线程使用；窗口枚举本身与线程无关，但调用频率低、耗时毫秒级。
 */
#include <QHash>
#include <array>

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
/// 窗口类名缓冲区长度（GetClassName 上限为 256）。
constexpr qint32 kClassNameLength = 256;
/// 窗口标题缓冲区长度：只用于展示，截断无害。
constexpr qint32 kTitleLength = 512;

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

std::optional<quintptr> findWindowForPathKey(const RunningSnapshot& snapshot,
                                             const QString& pathKey)
{
    if (pathKey.isEmpty())
    {
        return std::nullopt;
    }
    for (const RunningWindow& window : snapshot.windows)
    {
        if (window.pathKey == pathKey)
        {
            return window.handle;
        }
    }
    return std::nullopt;
}

std::optional<quintptr> findWindowForTargetKey(const RunningSnapshot& snapshot,
                                               const QString& targetKey,
                                               const QString& systemRootKey)
{
    const std::optional<quintptr> exact = findWindowForPathKey(snapshot, targetKey);
    if (exact.has_value() || systemRootKey.isEmpty() ||
        !targetKey.startsWith(systemRootKey + QLatin1Char('/')))
    {
        return exact;
    }
    // Win11 的记事本 / 画图等条目指向 %SystemRoot% 下的启动器存根，真实进程在 WindowsApps：
    // 路径对不上，但文件名相同。与 core::isTargetRunning() 的兜底保持一致
    const QString nameKey = core::processNameKey(targetKey);
    for (const RunningWindow& window : snapshot.windows)
    {
        if (core::processNameKey(window.pathKey) == nameKey)
        {
            return window.handle;
        }
    }
    return std::nullopt;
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
}  // namespace my_dock::win
