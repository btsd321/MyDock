/**
 * @file   AppBar.hpp
 * @brief  Windows AppBar 封装：让 dock 能预留屏幕工作区。
 *
 * @details
 * 通过 SHAppBarMessage 注册 AppBar，支持底/顶/左/右四边停靠。
 * 注册成功后系统会把工作区向内收缩，最大化窗口不会再压住 dock。
 * 注销（ABM_REMOVE）时系统自动恢复原始工作区。
 *
 * @note
 * - 每个 AppBar 绑定一个窗口句柄，窗口销毁前必须 detach()，否则会残留工作区占用。
 * - 多显示器下由调用方传入目标屏的矩形；SHAppBarMessage 对非主屏的预留行为在真机多屏已验证底边。
 * - callbackMessage() 返回本 AppBar 注册的回调消息号；调用方在 nativeEvent 里收到后
 *   按 lParam 中的 ABN_* 通知码分发（目前只用于 ABN_POSCHANGED）。
 */
#pragma once

#include <QRect>
#include <Qt>
#include <QtGlobal>

// windows.h / shellapi.h 必须按此顺序包含（shellapi 依赖 windows 类型），
// 且不能被 clang-format 重新排序，否则编译失败
// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
// clang-format on

namespace my_dock::win
{
/**
 * @brief AppBar 的注册、定位与注销；支持四边停靠。
 */
class AppBar
{
public:
    /**
     * @brief 构造未注册的 AppBar。
     */
    AppBar() = default;

    /**
     * @brief 析构时自动注销，避免工作区残留。
     */
    ~AppBar();

    AppBar(const AppBar&) = delete;
    AppBar& operator=(const AppBar&) = delete;

    /**
     * @brief 把 AppBar 绑定到窗口并注册到系统。
     * @param hwnd 目标窗口句柄，通常是 dock 窗口的 winId()。
     * @return 注册成功返回 true；已注册或句柄为空返回 false。
     */
    bool attach(HWND hwnd);

    /**
     * @brief 从系统注销 AppBar 并恢复工作区。
     */
    void detach();

    /**
     * @brief 是否已成功注册。
     * @return 已注册返回 true。
     */
    bool isAttached() const;

    /**
     * @brief 返回注册时使用的回调消息号，调用方用于在 nativeEvent 里识别 AppBar 通知。
     * @return 回调消息号；未注册时为 0。
     */
    UINT callbackMessage() const;

    /**
     * @brief 申请指定边缘的工作区矩形。
     * @param rect   期望占用的矩形（屏幕坐标）。
     * @param edge   停靠边（BottomEdge / TopEdge / LeftEdge / RightEdge）。
     * @param applied 可选输出参数，写入系统实际分配到的矩形。
     * @return 申请成功返回 true。
     */
    bool reserve(const QRect& rect, Qt::Edge edge, QRect* applied = nullptr);

private:
    HWND m_hwnd{nullptr};       ///< 绑定的窗口句柄
    UINT m_callbackMessage{0};  ///< 注册时使用的回调消息号
    bool m_attached{false};     ///< 是否已注册
};
}  // namespace my_dock::win
