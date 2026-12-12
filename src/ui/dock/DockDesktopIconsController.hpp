/**
 * @file   DockDesktopIconsController.hpp
 * @brief  桌面图标的显隐：Alt+I 切换、偏好的立即落盘、按偏好隐藏与退出 / 注销时的恢复。
 *
 * @details
 * 桌面图标是否可见由资源管理器自己持久保存（`FWF_NOICONS`，重启资源管理器后仍是隐藏），
 * 因此 dock 只用一份「由 dock 隐藏」的注册表标记记住自己做过的隐藏，并只恢复这一种情况：
 * - 切换：Alt+I 先读当前状态再取反，切换成功后把这次选择写进 `settings.desktopIconsHidden`；
 * - 隐藏：启动时按该偏好隐藏，只有隐藏确实改变了桌面状态才写标记（图标本来就是隐藏的不写，
 *   那不是 dock 改的）；
 * - 恢复：退出、注销与下次启动时按标记恢复显示，成功后删标记，失败保留标记等下一个时机再试。
 *
 * 标记按登录会话隔离：同用户的多个登录会话共用一份 HKCU，值名不带会话号时后启动的会话会
 * 清掉前一个会话的标记，前一个会话退出就不再恢复自己的桌面图标。会话号由
 * `sessionScopedDesktopIconsOps()` 拼进值名，写标记时顺带维护不带后缀的契约值——卸载自定义
 * 动作按那份值判断退出前要不要恢复桌面图标；取不到会话号时退回契约值（不做隔离）。
 *
 * 依赖与状态：
 * - 条目与设置的数据源（`core::DockModel`）与桌面图标守卫（`win::DesktopIconsGuard`）都由
 *   构造函数注入，本类不创建全局对象、不取单例；
 * - 唯一需要窗口配合的动作是弹一条非模态提示，经 `Callbacks` 注入。
 *
 * @note 全部方法只在 GUI 线程调用：桌面显隐走 STA COM，注册表读写同样要求 GUI 线程。
 * @warning 查询桌面图标状态失败（资源管理器未运行 / COM 不可用）与「当前是隐藏的」是两件事：
 *          拿不到状态时任何翻转都是猜（可能把用户想要的「显示」变成再隐藏一次），只提示不动作。
 */
#pragma once

#include <QString>
#include <QStringView>
#include <functional>

namespace my_dock::core
{
class DockModel;
}  // namespace my_dock::core

namespace my_dock::win
{
class DesktopIconsGuard;
struct DesktopIconsOps;
}  // namespace my_dock::win

namespace my_dock::ui
{
/**
 * @brief 本会话用的桌面图标操作集（真实桌面 + 按登录会话隔离的「由 dock 隐藏」标记）。
 * @return 标记值名带当前会话号的操作集；写标记时同时维护不带后缀的契约值，供卸载自定义动作读取。
 * @note 同用户的多个登录会话共用一份 HKCU，值名不带会话号时后启动的会话会清掉前一个会话的标记，
 *       前一个会话退出就不再恢复自己的桌面图标。取不到会话号时退回契约值（不做隔离）。
 *       只在 GUI 线程调用（桌面操作走 STA COM）。
 */
win::DesktopIconsOps sessionScopedDesktopIconsOps();

/**
 * @brief 桌面图标的显隐命令：切换、偏好落盘、按偏好隐藏与按标记恢复。
 */
class DockDesktopIconsController final
{
public:
    /**
     * @brief 构造注入的协作者：全部由 `DockWindow` 持有，本类只借用。
     */
    struct Context
    {
        core::DockModel& model;                ///< 条目与设置的数据源：偏好读写与立即落盘
        win::DesktopIconsGuard& desktopIcons;  ///< 桌面图标显隐与「由 dock 隐藏」标记
    };

    /**
     * @brief 需要窗口配合执行的动作（本类不发信号，直接回调）。
     */
    struct Callbacks
    {
        std::function<void(const QString&)> showTransientHint;  ///< 弹一条非模态提示
    };

    /**
     * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
     * @param context 协作者集合。
     */
    explicit DockDesktopIconsController(Context context);

    DockDesktopIconsController(const DockDesktopIconsController&) = delete;
    DockDesktopIconsController& operator=(const DockDesktopIconsController&) = delete;

    /**
     * @brief 注入窗口动作回调（构造后设置一次）。
     * @param callbacks 回调集合。
     */
    void setCallbacks(Callbacks callbacks);

    /**
     * @brief 读取桌面图标当前状态并取反（Alt+I）。
     * @note `isVisible()` 返回 `std::optional<bool>`：`nullopt` 表示**查询失败**
     *       （资源管理器未运行 / COM 不可用），与「当前是隐藏的」是两件事，失败时只提示不动作。
     */
    void toggleDesktopIcons();

    /**
     * @brief 启动时按持久化的 Alt+I 偏好恢复桌面图标的隐藏状态。
     * @param trigger 触发时机（目前为 `startup`），只用于日志。
     * @return 偏好为显示或图标已隐藏时返回 true；配置未加载成功、查询 / 切换失败返回 false。
     */
    bool applyDesktopIconsPreference(QStringView trigger);

    /**
     * @brief 桌面图标若是 dock 隐藏的（本会话的注册表标记还在），把它恢复显示。
     * @param trigger 触发时机（`startup` / `close` / `queryEndSession` / `endSession` /
     * `aboutToQuit` 之一），只用于日志。
     * @return 无需恢复、已恢复或图标本来可见时返回 true；恢复失败返回 false（标记保留）。
     * @note 幂等；退出 / 注销路径发现图标已可见时视为用户手动显示过，
     *       清除 `settings.desktopIconsHidden` 偏好。
     */
    bool restoreHiddenDesktopIcons(QStringView trigger);

private:
    /**
     * @brief 把 Alt+I 的当前选择写进设置并立即落盘。
     * @param hidden true 表示 dock 运行期间隐藏桌面图标。
     * @note 立即保存而不是延迟落盘：退出 / 注销路径上事件循环可能很快结束。
     */
    void updateDesktopIconsPreference(bool hidden);

    Context m_context;      ///< 构造注入的协作者
    Callbacks m_callbacks;  ///< 窗口动作回调
};
}  // namespace my_dock::ui
