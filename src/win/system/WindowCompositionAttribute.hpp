/**
 * @file   WindowCompositionAttribute.hpp
 * @brief  未导出的 `SetWindowCompositionAttribute` 封装：声明系统内部结构并在运行时取地址。
 *
 * @details
 * `SetWindowCompositionAttribute` 不在 SDK 头文件里导出，`ACCENT_POLICY` 等结构也没有公开
 * 定义。这里按 Windows 内部实现声明结构、从 user32.dll 取函数地址并缓存解析结果，再提供
 * 一个统一的 `setAccentPolicy()`。桌面壁纸模糊（DesktopWallpaper.cpp）与窗口亚克力
 * （WindowBackdrop.cpp）共用同一份实现，避免同一套结构在两个文件里各写一遍。
 *
 * @note 内部头：只允许 win/system 下的实现文件包含。
 * @note 取不到导出时函数指针为 nullptr，`setAccentPolicy()` 返回 false，由调用方静默降级。
 */
#pragma once

// clang-format off
// windows.h 先行，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

namespace my_dock::win::detail
{
/**
 * @brief `SetWindowCompositionAttribute` 使用的窗口属性编号。
 * @note 该枚举未在 SDK 中导出，取值来自 Windows 内部实现（AccentPolicy = 19）。
 */
enum class WindowCompositionAttribute : DWORD
{
    AccentPolicy = 19,  ///< 强调 / 模糊策略
};

/**
 * @brief 强调策略状态（对应系统内部的 ACCENT_STATE）。
 */
enum class AccentState : DWORD
{
    Disabled = 0,                   ///< 关闭
    EnableGradient = 1,             ///< 渐变（普通窗口状态，也用于清掉模糊）
    EnableTransparentGradient = 2,  ///< 透明渐变
    EnableBlurBehind = 3,           ///< 模糊（Win10 1803 之前的通用路径）
    EnableAcrylicBlurBehind = 4,    ///< 亚克力（Win10 1803+ / Win11）
};

/**
 * @brief 强调策略参数，字段布局必须与系统实现一致。
 */
struct AccentPolicy
{
    AccentState state{AccentState::Disabled};  ///< 策略状态
    DWORD flags{0};                            ///< 策略标志位
    DWORD gradientColor{0};                    ///< 渐变 / 亚克力底色（ABGR）
    DWORD animationId{0};                      ///< 动画标识，未使用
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
inline SetWindowCompositionAttributeFn resolveSetWindowCompositionAttribute()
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
 * @brief 给窗口设置强调策略（模糊 / 亚克力 / 关闭）。
 * @param hwnd 目标窗口。
 * @param state 策略状态。
 * @param gradientColor 亚克力 / 渐变的底色（0xAABBGGRR）；不需要时传 0。
 * @return 系统接受设置返回 true；API 缺失或调用失败返回 false。
 */
inline bool setAccentPolicy(HWND hwnd, AccentState state, DWORD gradientColor)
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
}  // namespace my_dock::win::detail
