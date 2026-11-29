/**
 * @file   WindowBackdrop.cpp
 * @brief  Windows 系统背景模糊（亚克力）的实现。
 *
 * @details
 * 两条路径按系统能力依次尝试：
 * 1. `DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, DWMSBT_TRANSIENTWINDOW)`：
 *    Win11 22H2（build 22621）起提供，由 DWM 在窗口背后合成系统亚克力；
 * 2. `SetWindowCompositionAttribute` 的 `ACCENT_ENABLE_ACRYLICBLURBEHIND`（Win10 1803+），
 *    失败再退一步用 `ACCENT_ENABLE_BLURBEHIND`（Win7/8 起就有的普通模糊）。
 *
 * 关闭时对应地把系统背景设为 `DWMSBT_NONE`，旧系统把 accent 策略设回「普通窗口」。
 * 任何一步失败都只返回 false 并记一条警告，由调用方退回纯色半透明背景。
 *
 * @note
 * - `DWMWA_SYSTEMBACKDROP_TYPE` 与 `DWMSBT_*` 在旧 SDK 的 dwmapi.h 里没有定义，
 *   这里按数值自行定义并在常量注释里写明来源。
 * - `SetWindowCompositionAttribute` 未在 SDK 头文件中导出，结构按 Windows 内部实现声明，
 *   运行时从 user32.dll 取地址；取不到就跳过这条路径。
 * - 所有函数都在 GUI 线程同步执行，单次调用只是一条系统 API，不存在阻塞或回调。
 *
 * @warning 亚克力只是可选增强：窗口没有透明背景、或整块被不透明内容盖住时，
 *          系统照样会「接受」设置但肉眼看不到效果，外观问题要去窗口层排查。
 */
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QOperatingSystemVersion>
#include <QString>

#include "win/system/WindowBackdrop.hpp"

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
Q_LOGGING_CATEGORY(lcWindowBackdrop, "mydock.win")

namespace
{
/// 亚克力能力门槛：Windows 11 22H2 的 build 号，`DWMWA_SYSTEMBACKDROP_TYPE` 从此版生效。
constexpr qint32 kWin11_22H2Build = 22621;

/// `DWMWA_SYSTEMBACKDROP_TYPE` 的属性号。
/// 来源：Windows SDK 10.0.22621 的 dwmapi.h（`DWMWA_SYSTEMBACKDROP_TYPE` = 38）；
/// 本仓库使用的 SDK 版本可能更旧、头文件里没有该常量，因此按数值定义，不依赖 SDK 版本。
constexpr DWORD kDwmwaSystemBackdropType = 38;

/// `DWMSBT_TRANSIENTWINDOW`：瞬态窗口（亚克力）背景，系统会给出磨砂模糊 + 色调。
constexpr DWORD kDwmsbtTransientWindow = 3;

/// `DWMSBT_NONE`：不使用系统背景，窗口恢复成普通窗口。
constexpr DWORD kDwmsbtNone = 1;

/// 亚克力策略的渐变底色（AABBGGRR）：深灰 + alpha 0x99，与 DesktopWallpaper.cpp 保持一致。
/// 必须给非零 alpha：GradientColor 全透明时 Win10 1803+ 与 Win11 会接受策略并返回成功，
/// 但既不模糊也不叠色，看起来就是完全没有效果。
constexpr DWORD kAcrylicGradientColor = 0x99101010;

/**
 * @brief `SetWindowCompositionAttribute` 使用的窗口属性编号。
 * @note 该枚举未在 SDK 中导出，取值来自 Windows 内部实现（AccentPolicy = 19）。
 */
enum class WindowCompositionAttribute : DWORD
{
    AccentPolicy = 19,  ///< 强调 / 模糊策略
};

/**
 * @brief 强调策略状态。
 */
enum class AccentState : DWORD
{
    Normal = 1,                   ///< 普通窗口，不加模糊（内部名称 ACCENT_NORMAL / GRADIENT）
    EnableBlurBehind = 3,         ///< 模糊（Win10 1803 之前的通用路径）
    EnableAcrylicBlurBehind = 4,  ///< 亚克力（Win10 1803+）
};

/**
 * @brief 强调策略参数，字段布局必须与系统实现一致。
 */
struct AccentPolicy
{
    AccentState state{AccentState::Normal};  ///< 策略状态
    DWORD flags{0};                          ///< 策略标志位
    DWORD gradientColor{0};                  ///< 渐变 / 亚克力底色（ABGR）
    DWORD animationId{0};                    ///< 动画标识，未使用
};

/**
 * @brief `SetWindowCompositionAttribute` 的参数结构。
 */
struct WindowCompositionAttributeData
{
    WindowCompositionAttribute attribute{WindowCompositionAttribute::AccentPolicy};  ///< 属性编号
    void* data{nullptr};                                                             ///< 属性数据
    SIZE_T sizeOfData{0};                                                            ///< 数据字节数
};

/**
 * @brief `SetWindowCompositionAttribute` 的函数原型。
 */
using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, WindowCompositionAttributeData*);

/**
 * @brief 解析 `SetWindowCompositionAttribute`，失败返回 nullptr。
 * @return 函数指针；系统不提供该 API 时返回 nullptr。
 * @note 结果缓存在函数内静态变量里，只查一次 user32.dll 导出表。
 */
SetWindowCompositionAttributeFn resolveSetWindowCompositionAttribute()
{
    static const SetWindowCompositionAttributeFn cached = []() -> SetWindowCompositionAttributeFn
    {
        const HMODULE module = ::GetModuleHandleW(L"user32.dll");
        if (module == nullptr)
        {
            return nullptr;
        }
        const FARPROC procedure = ::GetProcAddress(module, "SetWindowCompositionAttribute");
        if (procedure == nullptr)
        {
            return nullptr;
        }
        // 两步转换：FARPROC 直接转函数指针会触发 MSVC C4191，/W4 + /WX 下视为错误
        return reinterpret_cast<SetWindowCompositionAttributeFn>(
            reinterpret_cast<void*>(procedure));
    }();
    return cached;
}

/**
 * @brief 判断当前系统是否已经支持 DWM 系统背景属性。
 * @return 系统版本不低于 Windows 11 22H2 时返回 true。
 * @note 只做版本比较，不调用任何系统 API；无副作用。
 */
bool supportsSystemBackdrop()
{
    static const QOperatingSystemVersion threshold(QOperatingSystemVersion::Windows, 10, 0,
                                                   kWin11_22H2Build);
    return QOperatingSystemVersion::current() >= threshold;
}

/**
 * @brief 无头平台（minimal / offscreen）没有真实窗口与 DWM 合成，一律视作不支持。
 * @return 当前 Qt 平台插件是无头平台时返回 true。
 */
bool isHeadlessPlatform()
{
    const QString platform = QGuiApplication::platformName();
    return platform == QLatin1String("minimal") || platform == QLatin1String("offscreen");
}

/**
 * @brief 通过 DWM 系统背景属性设置窗口背景类型。
 * @param hwnd 目标窗口句柄。
 * @param backdropType `DWMSBT_*` 取值。
 * @return 系统接受设置返回 true。
 * @note 旧系统返回 E_INVALIDARG（属性号不认识），DWM 合成关闭或句柄无效时返回其他失败码，
 *       统一按「不支持」处理，由调用方继续尝试回退路径。
 */
bool setDwmBackdrop(HWND hwnd, DWORD backdropType)
{
    // 该属性期望一个 DWORD 指针，长度必须是 4 字节；显式转成 DWORD，
    // 避免 sizeof（size_t）到 DWORD 的窄化触发 /W4 的 C4267
    const HRESULT result = ::DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &backdropType,
                                                   static_cast<DWORD>(sizeof(backdropType)));
    return SUCCEEDED(result);
}

/**
 * @brief 通过 `SetWindowCompositionAttribute` 设置强调策略。
 * @param hwnd 目标窗口句柄。
 * @param state 强调策略状态。
 * @param gradientColor 渐变 / 亚克力底色（AABBGGRR），普通窗口与普通模糊传 0。
 * @return 系统接受设置返回 true；系统不提供该 API 时返回 false。
 */
bool setAccentPolicy(HWND hwnd, AccentState state, DWORD gradientColor)
{
    const SetWindowCompositionAttributeFn setAttribute = resolveSetWindowCompositionAttribute();
    if (setAttribute == nullptr)
    {
        return false;
    }

    AccentPolicy policy;
    policy.state = state;
    policy.gradientColor = gradientColor;

    WindowCompositionAttributeData data;
    data.attribute = WindowCompositionAttribute::AccentPolicy;
    data.data = &policy;
    data.sizeOfData = sizeof(policy);

    return setAttribute(hwnd, &data) != FALSE;
}

/**
 * @brief 把 `QWidget::winId()` 得到的整数句柄转成 HWND。
 * @param hwndHandle 句柄整数，调用方已保证大于 0。
 * @return 对应的 HWND。
 */
HWND toWindowHandle(qintptr hwndHandle)
{
    return reinterpret_cast<HWND>(static_cast<quintptr>(hwndHandle));
}
}  // namespace

bool WindowBackdrop::isSupported()
{
    return supportsSystemBackdrop();
}

bool WindowBackdrop::enableAcrylic(qintptr hwnd)
{
    if (hwnd <= 0 || isHeadlessPlatform())
    {
        return false;
    }

    const HWND window = toWindowHandle(hwnd);

    // 首选 Win11 22H2+ 的 DWM 系统背景属性：由 DWM 自己合成亚克力，
    // 不依赖未导出的内部 API，也没有「策略被忽略」的版本坑
    if (supportsSystemBackdrop() && setDwmBackdrop(window, kDwmsbtTransientWindow))
    {
        return true;
    }

    // 回退：Win10 1803+ 的亚克力策略；仍失败再用普通模糊（Win7/8 也能用）。
    // 注意 Win11 会忽略普通模糊（返回成功但没有任何效果），所以只把它当最后一档
    if (setAccentPolicy(window, AccentState::EnableAcrylicBlurBehind, kAcrylicGradientColor))
    {
        return true;
    }
    if (setAccentPolicy(window, AccentState::EnableBlurBehind, 0))
    {
        return true;
    }

    qCWarning(lcWindowBackdrop) << "启用亚克力背景失败，退回纯色背景，hwnd=" << hwnd
                                << " isSupported=" << WindowBackdrop::isSupported();
    return false;
}

bool WindowBackdrop::disable(qintptr hwnd)
{
    if (hwnd <= 0 || isHeadlessPlatform())
    {
        return false;
    }

    const HWND window = toWindowHandle(hwnd);

    // 与 enableAcrylic 对称：先关 DWM 系统背景，旧系统再把 accent 策略设回普通窗口
    if (supportsSystemBackdrop() && setDwmBackdrop(window, kDwmsbtNone))
    {
        return true;
    }
    if (setAccentPolicy(window, AccentState::Normal, 0))
    {
        return true;
    }

    qCWarning(lcWindowBackdrop) << "关闭窗口背景模糊失败，hwnd=" << hwnd;
    return false;
}
}  // namespace my_dock::win
