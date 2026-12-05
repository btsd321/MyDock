/**
 * @file   ForegroundScreen.cpp
 * @brief  ForegroundScreen 的实现：前台窗口过滤与「是否全屏应用」判定。
 *
 * @details
 * 判定顺序：前台句柄 → 进程（排除本进程）→ 可见 → 桌面外壳类名 → DWM cloaked →
 * 取真实可见矩形与窗口样式 → 与目标屏幕的原生矩形比较。
 *
 * @note 桌面（Progman / WorkerW）与任务栏（Shell_TrayWnd / Shell_SecondaryTrayWnd）都铺满
 *       屏幕，却都不是「用户正在操作的全屏应用」，先按类名排除；类名表来自
 *       `core::shellWindowClasses()`，与运行指示判定共用同一份，避免两处漂移。
 */
#include <QString>
#include <algorithm>
#include <array>

#include "core/RunningMatch.hpp"
#include "win/system/ForegroundScreen.hpp"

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
/// 窗口类名缓冲长度：外壳与常见应用类名都远小于此值。
constexpr qint32 kClassNameLength = 64;

/**
 * @brief 判断窗口是不是桌面外壳（桌面、任务栏）。
 * @param hwnd 窗口句柄。
 * @return 类名命中 `core::shellWindowClasses()` 返回 true。
 */
bool isShellWindow(HWND hwnd)
{
    std::array<wchar_t, kClassNameLength> className{};
    const qint32 length =
        static_cast<qint32>(::GetClassNameW(hwnd, className.data(), kClassNameLength));
    if (length <= 0)
    {
        return false;
    }
    const QString name = QString::fromWCharArray(className.data(), length);
    return core::shellWindowClasses().contains(name);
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

bool isFullscreenAppWindow(const QRect& windowRect, const QRect& screenRect, bool zoomed,
                           bool hasCaption, qint32 tolerance)
{
    if (!coversScreen(windowRect, screenRect, tolerance))
    {
        return false;
    }
    // 最大化 + 有标题栏 = 普通窗口：任务栏自动隐藏或副屏没开「所有显示器显示任务栏」时
    // 它也铺满整屏，但用户并没有进入全屏应用，dock 该照常贴边唤出
    return !(zoomed && hasCaption);
}

QRect nativeScreenRect(const QRect& screenGeometry, qreal devicePixelRatio)
{
    if (screenGeometry.isEmpty() || !(devicePixelRatio > 0.0))
    {
        return {};
    }
    const qreal width = static_cast<qreal>(screenGeometry.width()) * devicePixelRatio;
    const qreal height = static_cast<qreal>(screenGeometry.height()) * devicePixelRatio;
    return QRect(screenGeometry.topLeft(), QSize(qRound(width), qRound(height)));
}

bool foregroundIsFullscreenApp(const QRect& screenGeometry, qreal devicePixelRatio,
                               quintptr ownProcessId, qint32 tolerance)
{
    const QRect nativeScreen = nativeScreenRect(screenGeometry, devicePixelRatio);
    if (nativeScreen.isEmpty())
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
    const LONG_PTR style = ::GetWindowLongPtrW(foreground, GWL_STYLE);
    const bool hasCaption = (style & WS_CAPTION) == WS_CAPTION;
    const bool zoomed = ::IsZoomed(foreground) != FALSE;
    return isFullscreenAppWindow(windowRect, nativeScreen, zoomed, hasCaption, tolerance);
}
}  // namespace my_dock::win
