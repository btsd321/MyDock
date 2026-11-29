/**
 * @file   Taskbar.cpp
 * @brief  任务栏几何查询的实现：按原生矩形匹配显示器，再取主/副任务栏窗口的边与常态厚度。
 */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <string_view>

#include "win/shell/Taskbar.hpp"

namespace my_dock::win
{
namespace
{
/**
 * @brief 判断窗口所属进程是不是资源管理器。
 * @param hwnd 目标窗口。
 * @return 映像名以 `explorer.exe` 结尾返回 true。
 * @note 任何进程都能创建同名窗口类，只认外壳进程才能防住第三方的伪造任务栏。
 */
bool ownedByExplorer(HWND hwnd)
{
    DWORD processId = 0;
    ::GetWindowThreadProcessId(hwnd, &processId);
    if (processId == 0)
    {
        return false;
    }
    const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (process == nullptr)
    {
        return false;
    }
    std::array<wchar_t, 32768> path{};
    DWORD size = static_cast<DWORD>(path.size());
    const bool ok = ::QueryFullProcessImageNameW(process, 0, path.data(), &size) != FALSE;
    ::CloseHandle(process);
    if (!ok || size == 0)
    {
        return false;
    }
    const std::wstring_view image(path.data(), size);
    constexpr std::wstring_view kExplorer = L"explorer.exe";
    return image.size() >= kExplorer.size() &&
           image.substr(image.size() - kExplorer.size()) == kExplorer;
}

/**
 * @brief 把 QScreen 的逻辑边界换算成显示器原生矩形。
 * @param screenGeometry 该屏幕的边界（`QScreen::geometry()`）。
 * @param devicePixelRatio 像素比。
 * @return 原生矩形（宽高乘像素比，原点保持 Qt 的原生坐标）。
 * @note Qt 在 Windows 上的屏幕原点就是原生坐标，只有宽高是逻辑像素；把原点也乘一次
 *       会让副屏整体偏一个像素比，永远匹配不到 `rcMonitor`。
 */
RECT nativeMonitorRect(const QRect& screenGeometry, qreal devicePixelRatio)
{
    const qreal ratio = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    const auto scale = [ratio](qint32 value)
    {
        return static_cast<LONG>(std::lround(static_cast<qreal>(value) * ratio));
    };
    RECT rect{};
    rect.left = screenGeometry.left();
    rect.top = screenGeometry.top();
    rect.right = rect.left + scale(screenGeometry.width());
    rect.bottom = rect.top + scale(screenGeometry.height());
    return rect;
}

/**
 * @brief 判断两个原生矩形是否是同一块显示器（允许取整误差）。
 * @param lhs 显示器边界。
 * @param rhs 另一份边界。
 * @return 四条边都在 2px 以内返回 true。
 */
bool sameMonitor(const RECT& lhs, const RECT& rhs)
{
    constexpr LONG kTolerance = 2;
    return std::abs(lhs.left - rhs.left) <= kTolerance &&
           std::abs(lhs.top - rhs.top) <= kTolerance &&
           std::abs(lhs.right - rhs.right) <= kTolerance &&
           std::abs(lhs.bottom - rhs.bottom) <= kTolerance;
}

/**
 * @brief 按原生矩形找目标显示器。
 * @param wanted 期望的显示器原生矩形。
 * @return 找到的显示器边界；找不到返回 `std::nullopt`。
 */
std::optional<RECT> monitorRect(const RECT& wanted)
{
    struct Context
    {
        const RECT& wanted;
        std::optional<RECT> result;
    };
    Context context{wanted, std::nullopt};

    const auto callback = [](HMONITOR monitor, HDC, LPRECT, LPARAM lparam) -> BOOL
    {
        auto* ctx = reinterpret_cast<Context*>(lparam);
        if (ctx == nullptr)
        {
            return FALSE;
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!::GetMonitorInfoW(monitor, &info))
        {
            return TRUE;
        }
        if (!sameMonitor(info.rcMonitor, ctx->wanted))
        {
            return TRUE;
        }
        ctx->result = info.rcMonitor;
        return FALSE;
    };
    ::EnumDisplayMonitors(nullptr, nullptr, callback, reinterpret_cast<LPARAM>(&context));
    return context.result;
}

/**
 * @brief 任务栏窗口的枚举上下文。
 */
struct SearchContext
{
    RECT monitor{};                       ///< 目标显示器原生边界
    qreal devicePixelRatio{1.0};          ///< 像素比
    std::optional<TaskbarMetrics> found;  ///< 匹配到的任务栏
};

/**
 * @brief 枚举回调：把一个任务栏窗口交给纯判定逻辑。
 * @param hwnd 当前窗口。
 * @param lparam 指向 SearchContext。
 * @return 恒为 TRUE（匹配成功后由 found 判断，不再采纳后续结果）。
 */
BOOL CALLBACK onWindow(HWND hwnd, LPARAM lparam)
{
    auto* context = reinterpret_cast<SearchContext*>(lparam);
    if (context == nullptr || context->found.has_value())
    {
        return TRUE;
    }

    wchar_t className[64]{};
    if (::GetClassNameW(hwnd, className, static_cast<int>(std::size(className))) == 0)
    {
        return TRUE;
    }
    const std::wstring_view name(className);
    if (name != L"Shell_TrayWnd" && name != L"Shell_SecondaryTrayWnd")
    {
        return TRUE;
    }
    if (!::IsWindowVisible(hwnd) || !ownedByExplorer(hwnd))
    {
        return TRUE;
    }

    RECT rect{};
    if (!::GetWindowRect(hwnd, &rect))
    {
        return TRUE;
    }
    const QRect barRect(QPoint(rect.left, rect.top),
                        QSize(rect.right - rect.left, rect.bottom - rect.top));
    const QRect monitorRectQt(QPoint(context->monitor.left, context->monitor.top),
                              QSize(context->monitor.right - context->monitor.left,
                                    context->monitor.bottom - context->monitor.top));
    context->found = classifyTaskbarRect(barRect, monitorRectQt, context->devicePixelRatio);
    return TRUE;
}
}  // namespace

std::optional<TaskbarMetrics> classifyTaskbarRect(const QRect& barRect, const QRect& monitorRect,
                                                  qreal devicePixelRatio)
{
    if (barRect.isEmpty() || monitorRect.isEmpty() || devicePixelRatio <= 0.0)
    {
        return std::nullopt;
    }

    // 沿边方向：长边是水平方向的就是横向任务栏
    const bool horizontal = barRect.width() >= barRect.height();
    const qint32 overlap = horizontal ? std::min(barRect.right(), monitorRect.right()) -
                                            std::max(barRect.left(), monitorRect.left())
                                      : std::min(barRect.bottom(), monitorRect.bottom()) -
                                            std::max(barRect.top(), monitorRect.top());
    const qint32 span = horizontal ? monitorRect.width() : monitorRect.height();
    // 至少覆盖显示器的一半：相邻屏那条任务栏覆盖不到本屏的边
    if (span <= 0 || overlap * 2 < span)
    {
        return std::nullopt;
    }

    const qreal pixels =
        horizontal ? static_cast<qreal>(barRect.height()) : static_cast<qreal>(barRect.width());
    const qint32 thickness = static_cast<qint32>(std::lround(pixels / devicePixelRatio));
    if (thickness <= 0)
    {
        return std::nullopt;
    }

    // 自动隐藏时窗口整体在显示器外、可见时压在边内：两种情况都看中心线落在哪一侧，
    // 并要求中心线离目标边不超过两个厚度（排除更远位置上别的窗口）
    TaskbarMetrics metrics;
    metrics.thickness = thickness;
    const qint32 nativeThickness = static_cast<qint32>(std::lround(pixels));
    const qint32 tolerance = nativeThickness * 2;
    if (horizontal)
    {
        const qint32 centerY = barRect.center().y();
        const qint32 monitorCenterY = monitorRect.center().y();
        if (centerY >= monitorCenterY)
        {
            if (barRect.top() < monitorRect.bottom() - tolerance)
            {
                return std::nullopt;
            }
            metrics.edge = Qt::BottomEdge;
        }
        else
        {
            if (barRect.bottom() > monitorRect.top() + tolerance)
            {
                return std::nullopt;
            }
            metrics.edge = Qt::TopEdge;
        }
    }
    else
    {
        const qint32 centerX = barRect.center().x();
        const qint32 monitorCenterX = monitorRect.center().x();
        if (centerX >= monitorCenterX)
        {
            if (barRect.left() < monitorRect.right() - tolerance)
            {
                return std::nullopt;
            }
            metrics.edge = Qt::RightEdge;
        }
        else
        {
            if (barRect.right() > monitorRect.left() + tolerance)
            {
                return std::nullopt;
            }
            metrics.edge = Qt::LeftEdge;
        }
    }
    return metrics;
}

std::optional<TaskbarMetrics> taskbarMetrics(const QRect& screenGeometry, qreal devicePixelRatio)
{
    if (screenGeometry.isEmpty())
    {
        return std::nullopt;
    }
    const qreal ratio = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    const std::optional<RECT> monitor = monitorRect(nativeMonitorRect(screenGeometry, ratio));
    if (!monitor.has_value())
    {
        return std::nullopt;
    }
    SearchContext context;
    context.monitor = *monitor;
    context.devicePixelRatio = ratio;
    ::EnumWindows(&onWindow, reinterpret_cast<LPARAM>(&context));
    return context.found;
}
}  // namespace my_dock::win
