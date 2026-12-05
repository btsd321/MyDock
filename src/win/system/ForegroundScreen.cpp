/**
 * @file   ForegroundScreen.cpp
 * @brief  ForegroundScreen 的实现：前台窗口过滤与「是否铺满屏幕」判定。
 *
 * @details
 * 判定顺序：前台句柄 → 进程（排除本进程）→ 可见 → 桌面外壳类名 → DWM cloaked →
 * 取真实可见矩形 → 与目标屏幕的原生矩形比较。
 *
 * @note 桌面（Progman / WorkerW）与任务栏（Shell_TrayWnd / Shell_SecondaryTrayWnd）都铺满
 *       屏幕，却都不是「用户正在操作的全屏应用」，必须先按类名排除。
 */
#include <dwmapi.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <string_view>

#include "win/system/ForegroundScreen.hpp"

namespace my_dock::win
{
namespace
{
/// 铺满屏幕但不代表「有全屏应用在前台」的桌面外壳窗口类名。
constexpr std::array<const wchar_t*, 4> kShellWindowClasses{
    L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd"};

/**
 * @brief 判断窗口是不是桌面外壳（桌面、任务栏）。
 * @param hwnd 窗口句柄。
 * @return 类名命中白名单返回 true。
 */
bool isShellWindow(HWND hwnd)
{
    std::array<wchar_t, 64> className{};
    const int length = ::GetClassNameW(hwnd, className.data(), static_cast<int>(className.size()));
    if (length <= 0)
    {
        return false;
    }
    const std::wstring_view name(className.data(), static_cast<size_t>(length));
    return std::any_of(kShellWindowClasses.cbegin(), kShellWindowClasses.cend(),
                       [name](const wchar_t* candidate)
                       {
                           return name == candidate;
                       });
}

/**
 * @brief 判断窗口是否被 DWM 标记为 cloaked（隐藏的 UWP、虚拟桌面上的非当前窗口等）。
 * @param hwnd 窗口句柄。
 * @return cloaked 返回 true；查询失败按未 cloaked 处理。
 */
bool isCloaked(HWND hwnd)
{
    DWORD cloaked = 0;
    if (FAILED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))))
    {
        return false;
    }
    return cloaked != 0;
}

/**
 * @brief 取窗口的真实可见矩形。
 * @param hwnd 窗口句柄。
 * @return 原生像素矩形；优先 DWM 扩展边框，取不到时回退 `GetWindowRect`；失败返回空。
 */
QRect windowFrameRect(HWND hwnd)
{
    RECT rect{};
    if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect))))
    {
        return QRect(QPoint(rect.left, rect.top),
                     QSize(rect.right - rect.left, rect.bottom - rect.top));
    }
    if (::GetWindowRect(hwnd, &rect) == FALSE)
    {
        return {};
    }
    return QRect(QPoint(rect.left, rect.top),
                 QSize(rect.right - rect.left, rect.bottom - rect.top));
}
}  // namespace

bool coversScreen(const QRect& windowRect, const QRect& screenRect, qint32 tolerance)
{
    if (windowRect.isEmpty() || screenRect.isEmpty())
    {
        return false;
    }
    const qint32 slack = std::max<qint32>(0, tolerance);
    return windowRect.left() <= screenRect.left() + slack &&
           windowRect.top() <= screenRect.top() + slack &&
           windowRect.right() >= screenRect.right() - slack &&
           windowRect.bottom() >= screenRect.bottom() - slack;
}

bool foregroundCoversScreen(const QRect& screenGeometry, qreal devicePixelRatio,
                            quintptr ownProcessId, qint32 tolerance)
{
    if (screenGeometry.isEmpty() || !(devicePixelRatio > 0.0))
    {
        return false;
    }
    const HWND foreground = ::GetForegroundWindow();
    if (foreground == nullptr)
    {
        return false;
    }
    DWORD processId = 0;
    ::GetWindowThreadProcessId(foreground, &processId);
    if (processId == 0 || static_cast<quintptr>(processId) == ownProcessId)
    {
        return false;
    }
    if (::IsWindowVisible(foreground) == FALSE || isShellWindow(foreground) ||
        isCloaked(foreground))
    {
        return false;
    }
    const QRect windowRect = windowFrameRect(foreground);
    if (windowRect.isEmpty())
    {
        return false;
    }
    // Qt 在 Windows 上的屏幕原点就是原生坐标，只有宽高按像素比缩放
    const QSize nativeSize(qRound(static_cast<qreal>(screenGeometry.width()) * devicePixelRatio),
                           qRound(static_cast<qreal>(screenGeometry.height()) * devicePixelRatio));
    return coversScreen(windowRect, QRect(screenGeometry.topLeft(), nativeSize), tolerance);
}
}  // namespace my_dock::win
