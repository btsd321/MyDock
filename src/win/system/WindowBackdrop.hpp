/**
 * @file   WindowBackdrop.hpp
 * @brief  Windows 系统背景模糊（亚克力）封装：让窗口背后由 DWM 绘制模糊。
 *
 * @details
 * 只负责「让系统在窗口背后画模糊 / 恢复普通窗口」，不做窗口样式改造：
 * - 首选 Win11 22H2 起的 `DWMWA_SYSTEMBACKDROP_TYPE`（`DWMSBT_TRANSIENTWINDOW`，
 *   即系统亚克力）；
 * - 旧系统退回未导出的 `SetWindowCompositionAttribute`（亚克力策略，失败再试普通模糊）。
 *
 * 每个接口都可能在正常环境里返回 false（Win10 1803 之前的系统、DWM 合成关闭、
 * 远程桌面、精简版系统），**调用方必须把它当成可选效果静默降级**，不能弹窗、不能阻塞启动。
 *
 * @note
 * - 头文件不暴露 `windows.h`：窗口句柄以 `qintptr` 传入（`QWidget::winId()`），
 *   Win32 类型只出现在 .cpp 里。
 * - 所有接口都是纯同步、无回调、无后台线程；单次调用是一条系统 API，不会阻塞 GUI 线程。
 * - 本类不碰 `Qt::WA_TranslucentBackground` 与窗口标志，那属于窗口层；半透明窗口是否真正
 *   显示模糊还取决于窗口本身是否带透明背景。
 * - 句柄小于等于 0 时接口直接返回 false，不做任何系统调用。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief 系统级背景模糊（亚克力）的开关与能力查询。
 */
class WindowBackdrop
{
public:
    /**
     * @brief 查询当前系统是否支持亚克力背景。
     * @return Windows 11 22H2（build 22621）及以上返回 true。
     * @note 纯版本查询，不触碰任何窗口、不产生副作用；返回 true 也只代表系统具备该能力，
     *       单次 `enableAcrylic` 仍可能因为窗口状态（如 DWM 合成关闭）失败。
     */
    static bool isSupported();

    /**
     * @brief 给指定窗口启用亚克力背景。
     * @param hwnd 目标窗口句柄（`QWidget::winId()` 转成的整数）。
     * @return 系统接受设置返回 true；句柄无效、系统不支持或所有路径都失败时返回 false。
     * @note 返回 false 是正常降级路径，调用方应退回纯色半透明背景，不得据此报错。
     * @note 重复调用是幂等的：已经启用过的窗口再次调用只会再设置一遍同样的属性。
     */
    static bool enableAcrylic(qintptr hwnd);

    /**
     * @brief 关闭背景模糊，把窗口恢复成普通（半透明）窗口。
     * @param hwnd 目标窗口句柄（`QWidget::winId()` 转成的整数）。
     * @return 系统接受设置返回 true；句柄无效或两条路径都失败时返回 false。
     * @note 关闭后窗口背景由窗口层自己绘制，不会残留上一次的亚克力策略。
     */
    static bool disable(qintptr hwnd);
};
}  // namespace my_dock::win
