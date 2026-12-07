/**
 * @file   RunningWindows.cpp
 * @brief  可切换窗口的枚举与前置：EnumWindows 采集 + 置前（含前台锁绕过）。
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
#include <QLoggingCategory>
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
Q_STATIC_LOGGING_CATEGORY(lcRunningWindows, "mydock.win.running")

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
    // 判定顺序（与 core::isTargetRunning() 必须逐条一致，改一处要同步改另一处）：
    // 1. 先按完整路径键找；命中就直接返回，完全不看文件名。
    // 2. 只有「目标位于 %SystemRoot% 之下」且 systemRootKey 非空时才允许文件名兜底；
    //    其它目录一律不兜底，否则不同软件的同名 exe 会被当成同一个应用。
    // 3. 兜底只比较文件名键：Win11 的记事本 / 画图等条目指向 %SystemRoot% 下的启动器存根，
    //    真实进程在 WindowsApps 目录里，完整路径永远对不上。
    // 第 2 步的前置条件最容易在重构时写漏，而这个兜底一旦漏掉是静默失败：运行指示不亮、
    // 点图标不会前置已有窗口而是又起一个实例，日志里没有任何痕迹。
    const std::optional<quintptr> exact = findWindowForPathKey(snapshot, targetKey);
    if (exact.has_value() || systemRootKey.isEmpty() ||
        !targetKey.startsWith(systemRootKey + QLatin1Char('/')))
    {
        return exact;
    }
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

namespace
{
/**
 * @brief 前台窗口是否已经就是目标窗口（含它的根所有者、它的子窗口或同进程窗口）。
 * @param hwnd 目标窗口。
 * @return 目标窗口已在前台返回 true。
 * @note 只看 `GetForegroundWindow() == hwnd` 会把「激活后把焦点交给自己的对话框 / 启动画面」
 *       判成失败，进而白跑一遍置顶翻转；只看 `SetForegroundWindow` 的返回值又会在前台锁拒绝时
 *       误判成功。两者结合：句柄相等、根所有者相等、或前台窗口属于同一进程都算成功。
 * @note 同进程判定按「进程」而不是「窗口」：一个进程可以有多个顶层窗口（主窗口、独立文档窗口、
 *       浮动面板），激活后焦点落在其中任意一个都说明用户看到了这个应用，再翻转一次 z 序只会
 *       打扰用户。代价是进程有多个顶层窗口时不保证前台就是用户点的那一个。
 *       隐藏窗口（`IsWindowVisible` 为 0）不算命中：后台常驻的工具窗口不构成「应用已在前台」。
 */
bool isForegroundOf(HWND hwnd)
{
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr)
    {
        return false;
    }
    if (foreground == hwnd || GetAncestor(foreground, GA_ROOTOWNER) == hwnd)
    {
        return true;
    }
    DWORD targetPid = 0;
    DWORD foregroundPid = 0;
    GetWindowThreadProcessId(hwnd, &targetPid);
    GetWindowThreadProcessId(foreground, &foregroundPid);
    if (targetPid == 0 || targetPid != foregroundPid)
    {
        return false;
    }
    return IsWindowVisible(foreground) != 0;
}

/**
 * @brief 用合成 ALT 键解除前台锁。
 * @return 按键注入成功返回 true。
 * @note `SetForegroundWindow` 的文档写明「用户按下 ALT 键后系统会自动解锁前台锁定」，
 *       合成按键同样生效 —— 这是非前台进程把别的应用切到前台的标准做法。
 * @warning 合成按键送到**当前前台窗口**：单独一次 ALT 在资源管理器 / 浏览器里就是菜单激活键；
 *          若用户正按住 ALT，强制抬起会让修饰键状态错位。因此只在需要置前时才调用。
 */
bool unlockForeground()
{
    INPUT inputs[2] = {};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_MENU;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = VK_MENU;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    const UINT sent = ::SendInput(2, inputs, sizeof(INPUT));
    if (sent == 2)
    {
        return true;
    }
    if (sent == 1)
    {
        // 只进了 KEYDOWN：必须补一次 KEYUP，否则系统认为 ALT 一直按着，
        // 之后用户每次按键都会变成 ALT 组合键
        INPUT release{};
        release.type = INPUT_KEYBOARD;
        release.ki.wVk = VK_MENU;
        release.ki.dwFlags = KEYEVENTF_KEYUP;
        if (::SendInput(1, &release, sizeof(INPUT)) != 1)
        {
            qCWarning(lcRunningWindows) << "failed to release synthetic ALT";
            return false;
        }
        // down + up 都投递成功就等于解锁完成，调用方可以继续尝试置前
        return true;
    }
    return false;
}

/**
 * @brief 置前尝试的结果：把「窗口已不可见」与「系统拒绝置前」区分开。
 */
enum class RaiseResult
{
    Raised,      ///< 已置前，焦点情况见 `bringToForeground()` 的出参
    NotVisible,  ///< 快照之后窗口已隐藏，句柄不再指向可见窗口
    Refused      ///< 前台锁与置顶翻转都被系统拒绝
};

/**
 * @brief 把窗口弄到最前面；被前台锁拒绝时逐级绕过。
 * @param hwnd 目标窗口（调用方保证句柄有效，且不是最小化状态）。
 * @param foreground 置前成功时写入「是否真的拿到了前台焦点」；可为 nullptr。
 * @return 置前结果，见 `RaiseResult`。
 * @note 前台锁只允许**当前处于前台**的进程调用 `SetForegroundWindow`。点击 dock 时前台进程
 *       不保证是 dock（点开的菜单 / 缩略图会先拿到前台，用户也可能刚切到别的窗口），所以
 *       「直接置前」这一级不保证成功，真正的兜底是后两级：合成 ALT 解锁 → 异步置顶翻转。
 * @note 这里刻意不用 `BringWindowToTop` / `AttachThreadInput`：前者向目标线程同步发消息，
 *       遇到卡死的目标会把 dock 的 GUI 线程一起挂住；后者挂到**目标**线程并不能解除前台锁
 *       （锁跟随的是前台输入队列，不是目标线程）。
 * @note 三级都失败时没有更安全的兜底：剩下的手段要么同步等目标线程，要么会打乱用户当前的
 *       键盘焦点状态。此时返回 `Refused`，由 `activateWindow()` 把原因交给调用方。
 */
RaiseResult bringToForeground(HWND hwnd, bool* foreground)
{
    // 快照之后窗口可能已被隐藏（残留缩略图 / 菜单项）：先判可见性，否则会对一个永远不可能
    // 置前的窗口合成按键。这个信息本身就有意义 —— 窗口已不可见说明快照过期、目标应视为
    // 「不在运行」，所以用独立的结果值返回，而不是和「被系统拒绝」混成同一个 false
    if (IsWindowVisible(hwnd) == 0)
    {
        return RaiseResult::NotVisible;
    }
    // 先直接试：dock 恰好在前台时这一级就够。判据不能只看 SetForegroundWindow 的返回值
    // （前台锁拒绝时它可能仍然返回非零，只是闪一下任务栏），要看前台窗口是否真的落到目标上。
    // 点击时前台进程不一定是 dock，这一级可能被前台锁拒掉，靠下面两级兜底
    if (SetForegroundWindow(hwnd) != 0 && isForegroundOf(hwnd))
    {
        if (foreground != nullptr)
        {
            *foreground = true;
        }
        return RaiseResult::Raised;
    }

    // 绕过一：合成 ALT 解锁后再试（判据同上）
    if (unlockForeground() && SetForegroundWindow(hwnd) != 0 && isForegroundOf(hwnd))
    {
        if (foreground != nullptr)
        {
            *foreground = true;
        }
        return RaiseResult::Raised;
    }

    // 绕过二：用异步的 z-order 调整把窗口提到最前。SWP_ASYNCWINDOWPOS 把请求投递给窗口
    // 所属线程后立即返回，目标卡死也不会阻塞 dock 的 GUI 线程
    ::SetLastError(0);
    const LONG_PTR exStyle = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const bool styleKnown = exStyle != 0 || ::GetLastError() == 0;
    const bool wasTopmost = styleKnown && (exStyle & WS_EX_TOPMOST) != 0;
    bool raised = false;
    if (wasTopmost)
    {
        // 本来就是置顶窗口：只把它调到置顶组最前，不动它的 TOPMOST 状态
        raised = ::SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                                SWP_NOMOVE | SWP_NOSIZE | SWP_ASYNCWINDOWPOS) != 0;
    }
    else
    {
        // 先置顶再取消置顶：在置顶组里排到最前，再在普通窗口里排到最前
        const bool pinned = ::SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                           SWP_NOMOVE | SWP_NOSIZE | SWP_ASYNCWINDOWPOS) != 0;
        raised = pinned && ::SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                                          SWP_NOMOVE | SWP_NOSIZE | SWP_ASYNCWINDOWPOS) != 0;
        if (pinned && !raised)
        {
            // 第二段没投递成功：把窗口从置顶组里放回去，不能让第三方窗口被永久钉在最上层
            ::SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_ASYNCWINDOWPOS);
        }
    }
    if (!raised)
    {
        return RaiseResult::Refused;
    }
    if (foreground != nullptr)
    {
        // 异步请求刚投递，此刻 GetForegroundWindow() 仍是旧值，无法确认焦点是否转移：
        // 这一级只报告「已把窗口提到最前」
        *foreground = false;
    }
    return RaiseResult::Raised;
}
}  // namespace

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

    // 最小化窗口只投递恢复请求，不做置前升级：恢复请求本身就会激活窗口，而对最小化窗口直接
    // SetForegroundWindow 只会让任务栏闪一下；升级用的合成按键 / 置顶翻转还会把「可能已经
    // 卡死」的目标一起卷进同步交互。
    // 用 ShowWindowAsync 而不是 ShowWindow：同步版要等目标进程处理完消息才返回，
    // 用户想切过去的往往正是「未响应」的应用，dock 主线程会被一起冻住；
    // 它的返回值是「窗口此前是否可见」，不是投递结果，不能拿来判失败。
    if (IsIconic(hwnd) != 0)
    {
        ShowWindowAsync(hwnd, SW_RESTORE);
        return true;
    }

    bool foreground = false;
    switch (bringToForeground(hwnd, &foreground))
    {
        case RaiseResult::Raised:
            if (!foreground)
            {
                // 用户看到窗口在前面，但键盘焦点可能还在原窗口：这条要能在 release 日志里看到
                qCWarning(lcRunningWindows) << "window raised without foreground focus" << handle;
            }
            return true;
        case RaiseResult::NotVisible:
            // 快照过期：窗口在枚举之后被隐藏了。调用方据此把目标当作「不在运行」，
            // 走启动新实例的分支，而不是把这次点击报告成成功
            if (error != nullptr)
            {
                *error = QStringLiteral("窗口已不可见（快照已过期）");
            }
            return false;
        case RaiseResult::Refused:
            break;
    }
    if (error != nullptr)
    {
        *error = QStringLiteral("置前失败（前台锁拒绝且置顶也被系统拒绝）");
    }
    return false;
}
}  // namespace my_dock::win
