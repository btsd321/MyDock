/**
 * @file   DockPowerActions.hpp
 * @brief  电源动作、开机自启与系统设置入口的命令处理。
 *
 * @details
 * 本类承接「让系统改变状态」的那几类命令：
 * - 电源菜单：锁定 / 睡眠 / 注销 / 重启 / 关机，重启与关机执行前二次确认；
 * - 应用中心电源条目按稳定动作键（lock / sleep / signout / restart / shutdown）执行单个动作；
 * - Windows 设置入口（`ms-settings:`）；
 * - 开机自启：按配置对账注册表里的 Run 值，以及采纳 MSI 安装向导写的一次性选项。
 *
 * 依赖与状态：
 * - 条目与设置的数据源、宿主窗口、自动隐藏状态机与当前皮肤都由构造函数注入，本类不创建
 *   全局对象、不取单例；
 * - 需要窗口配合的动作（结束按下状态、按状态机排延迟隐藏、菜单动作图标、非模态提示）经
 *   `Callbacks` 注入。
 *
 * @note 菜单、确认框与失败提示都是模态的，整段交互由 `ModalScope` 占用自动隐藏：否则
 *       dock 滑出屏幕会把对话框的父窗口一起带走。
 * @note 只在 GUI 线程调用：菜单、消息框与注册表操作都要求 GUI 线程。
 * @warning 电源动作会真的让系统进入睡眠、注销、重启或关机，用例与本地调试不要走到那条路径。
 */
#pragma once

#include <QIcon>
#include <QString>
#include <functional>

#include "ui/common/MenuActionIcons.hpp"

class QWidget;

namespace my_dock::core
{
class DockModel;
}  // namespace my_dock::core

namespace my_dock::render
{
class SkinManager;
}  // namespace my_dock::render

namespace my_dock::ui
{
class DockVisibilityController;

/**
 * @brief 电源动作、开机自启与系统设置入口的命令处理器。
 */
class DockPowerActions final
{
public:
    /**
     * @brief 构造注入的协作者：全部由 `DockWindow` 持有，本类只借用。
     */
    struct Context
    {
        core::DockModel& model;                ///< 条目与设置的数据源：自启动对账与安装器选项采纳
        QWidget& window;                       ///< 宿主窗口：菜单、确认框与失败提示的父窗口
        DockVisibilityController& visibility;  ///< 自动隐藏状态机：模态期间占用
        render::SkinManager& skin;             ///< 当前皮肤：电源菜单的配色
    };

    /**
     * @brief 需要窗口配合执行的动作（本类不发信号，直接回调）。
     */
    struct Callbacks
    {
        std::function<void()> endPress;                         ///< 结束按下 / 拖拽状态（弹菜单前）
        std::function<void()> scheduleHideUnlessUnderMouse;     ///< 光标不在窗口上时排隐藏
        std::function<QIcon(MenuAction)> actionIcon;            ///< 菜单动作图标（已染色）
        std::function<void(const QString&)> showTransientHint;  ///< 弹一条非模态提示
    };

    /**
     * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
     * @param context 协作者集合。
     */
    explicit DockPowerActions(Context context);

    DockPowerActions(const DockPowerActions&) = delete;
    DockPowerActions& operator=(const DockPowerActions&) = delete;

    /**
     * @brief 注入窗口动作回调（构造后设置一次）。
     * @param callbacks 回调集合。
     */
    void setCallbacks(Callbacks callbacks);

    /**
     * @brief 弹出电源菜单（锁定 / 睡眠 / 注销 / 重启 / 关机）。
     * @note 菜单与随后可能弹出的确认框、失败提示都走 `ModalScope`，期间 dock 不自动隐藏。
     * @note 重启与关机在真正执行前会二次确认。
     */
    void showPowerMenu();

    /**
     * @brief 执行应用中心电源条目指定的动作。
     * @param target 稳定动作键：lock / sleep / signout / restart / shutdown。
     * @param label 条目显示名，用于确认框与失败提示。
     * @note 重启与关机执行前二次确认；未识别的 target 直接忽略。
     */
    void performPowerTarget(const QString& target, const QString& label);

    /**
     * @brief 打开 Windows 设置（`ms-settings:`）。
     * @note 打不开时给一条非模态提示，否则「点了没反应」和失败在视觉上没有区别。
     */
    void openSystemSettings();

    /**
     * @brief 让注册表里的自启动项与当前设置一致（启动时与打开设置窗口前各调用一次）。
     * @param error 可选错误输出，失败时的中文原因。
     * @return 配置为开且写入成功、或配置为关且删除成功（本来就没有也算）返回 true；
     *         注册表读写失败或配置未加载成功返回 false。
     * @note 主要用途是「程序换过目录」后把注册表里的旧路径改写成当前 exe；配置为关时
     *       顺便清掉遗留值。配置文件读失败时**不做任何改动**。
     */
    bool syncAutoStart(QString* error);

    /**
     * @brief 采纳 MSI 安装向导写入的一次性自启动选项（`InstallerAutoStart`）。
     * @param error 可选错误输出，采纳失败时的中文原因。
     * @return 没有该值、采纳成功或丢弃了无效值时返回 true；配置未加载成功或读值 /
     *         落盘 / 删值失败返回 false。
     * @note 启动时必须在 `syncAutoStart()` 之前调用：否则对账会按配置里的旧值删掉安装器
     *       刚写的 Run 值。配置读失败时既不采纳也不删除注册表值。
     */
    bool adoptInstallerOptions(QString* error);

private:
    Context m_context;      ///< 构造注入的协作者
    Callbacks m_callbacks;  ///< 窗口动作回调
};
}  // namespace my_dock::ui
