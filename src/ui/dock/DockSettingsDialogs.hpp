/**
 * @file   DockSettingsDialogs.hpp
 * @brief  应用中心、图标设置与 Dock 设置窗口的命令处理。
 *
 * @details
 * 本类承接「设置类窗口」这一族命令：对话框由这里创建并 `exec()`，结果写回模型后让窗口应用：
 * - 应用中心：选中的条目追加进 dock；选中的小部件改为请求宿主建窗口（落点是桌面）；
 * - 图标设置：保存后改写条目的 target / iconPath / itemClass / name，并重新预热图标；
 * - Dock 设置：打开前把注册表里的自启动项与配置对账，编辑期间释放全部全局热键（否则
 *   `RegisterHotKey` 会把用户想录进按键编辑器的组合抢走），关闭后**无条件**重注册；
 * - 设置回写：按「改了什么」决定重读皮肤、重建几何、改帧率、重排工作区预留与去抖落盘。
 *
 * 依赖与状态：
 * - 条目与设置的数据源、宿主窗口、文件夹列表菜单指针、自动隐藏状态机、当前皮肤与图标解析由
 *   构造函数注入，本类不创建全局对象、不取单例；
 * - 开机自启对账复用 `DockPowerActions`：设置窗口打开前要拿注册表的真实状态与配置比对；
 * - 需要窗口与既有命令配合的动作（条目写回、重算几何、预热图标、应用设置与帧率、全局热键
 *   注册 / 释放、工作区预留、悬停与唤出、去抖落盘、小部件显隐与提示）经 `Callbacks` 注入；
 * - 「设置窗口已打开」的标记由本类持有：设置窗口由全局热键打开，模态对话框的嵌套事件循环里
 *   仍会再次触发，没有这道闸门会叠出第二个窗口、两份设置副本互相覆盖。
 *
 * @note 全部方法只在 GUI 线程调用：对话框、全局热键与注册表操作都要求 GUI 线程。
 * @note 对话框是模态的：期间用 `ModalScope` 占用自动隐藏，否则 dock 滑出屏幕会把对话框的
 *       父窗口一起带走。
 */
#pragma once

#include <QList>
#include <QString>
#include <functional>

#include "core/DockItem.hpp"

class QWidget;

namespace my_dock::core
{
class DockModel;
struct DockSettings;
}  // namespace my_dock::core

namespace my_dock::render
{
class SkinManager;
}  // namespace my_dock::render

namespace my_dock::widgets
{
// 只按值出现在回调签名里，前置声明（不透明枚举）够用，完整定义在 .cpp 里取用
enum class WidgetType : qint32;
}  // namespace my_dock::widgets

namespace my_dock::win
{
class IconLoader;
}  // namespace my_dock::win

namespace my_dock::ui
{
class DockPowerActions;
class DockSettingsDialog;
class DockVisibilityController;
class FolderMenu;

/**
 * @brief 应用中心、图标设置与 Dock 设置窗口的命令处理器。
 */
class DockSettingsDialogs final
{
public:
    /**
     * @brief 构造注入的协作者：全部由 `DockWindow` 持有，本类只借用。
     *
     * @note `folderMenu` 是 `DockWindow` 成员的引用：菜单指针的读写主要在
     *       `DockFolderMenuController`，本类只把改「一次显示多少个图标」交给窗口的那个菜单。
     */
    struct Context
    {
        core::DockModel& model;                ///< 条目与设置的数据源：写回、落盘与图标刷新
        QWidget& window;                       ///< 宿主窗口：对话框的父窗口与重绘
        FolderMenu*& folderMenu;               ///< 当前展开的文件夹列表菜单（改列表容量时用）
        DockVisibilityController& visibility;  ///< 自动隐藏状态机：模态占用与隐藏延迟
        render::SkinManager& skin;             ///< 当前皮肤与可用皮肤列表：对话框配色与换肤
        win::IconLoader& icons;                ///< shell 图标解析：图标设置对话框的图标预览
        DockPowerActions& powerActions;        ///< 开机自启对账：设置窗口打开前同步注册表
    };

    /**
     * @brief 需要窗口与既有命令配合执行的动作（本类不发信号，直接回调）。
     * @note `applyItems` 是条目写回的统一出口，实现仍在 `DockSystemActions`；其余字段都转发
     *       到窗口注入的同一条实现。
     */
    struct Callbacks
    {
        std::function<void(QList<core::DockItem>, bool)> applyItems;        ///< 写回条目并刷新界面
        std::function<bool(widgets::WidgetType, bool)> showOrCreateWidget;  ///< 小部件显隐 / 新建
        std::function<void(const QString&)> showTransientHint;              ///< 弹一条非模态提示
        std::function<void()> scheduleHideUnlessUnderMouse;   ///< 光标不在窗口上时排一次隐藏
        std::function<void(qint32)> applyFrameRate;           ///< 只应用绘制帧率
        std::function<void()> releaseGlobalHotkeys;           ///< 释放全部全局热键
        std::function<void()> registerGlobalHotkeys;          ///< 重新注册全局热键
        std::function<void()> applySettings;                  ///< 应用布局 / 行为 / 帧率设置
        std::function<void()> refreshWorkAreaReservation;     ///< 重算工作区预留（AppBar）
        std::function<void(qsizetype)> updateHover;           ///< 切换悬停下标（-1 收起）
        std::function<void(bool)> revealIfAutoHideTurnedOff;  ///< 关掉自动隐藏时唤出
        std::function<void()> scheduleSettingsSave;           ///< 延迟落盘设置
    };

    /**
     * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
     * @param context 协作者集合。
     */
    explicit DockSettingsDialogs(Context context);

    DockSettingsDialogs(const DockSettingsDialogs&) = delete;
    DockSettingsDialogs& operator=(const DockSettingsDialogs&) = delete;

    /**
     * @brief 注入窗口动作回调（构造后设置一次）。
     * @param callbacks 回调集合。
     */
    void setCallbacks(Callbacks callbacks);

    /**
     * @brief 打开应用中心：选中的条目追加进 dock，选中的小部件应用改为请求宿主建窗口。
     * @note 对话框保持打开，用户可以连续添加多个图标；每次选择立即写入配置并应用。
     */
    void openAppCenter();

    /**
     * @brief 弹出「图标设置」对话框，保存后写回 dock.json 并刷新图标。
     * @param index 条目下标；越界直接返回。
     */
    void openIconSettings(qsizetype index);

    /**
     * @brief 弹出「Dock 设置」窗口；改动即时落盘并应用。
     * @note 设置窗口已开着时直接返回：它由全局热键打开，模态嵌套事件循环里仍会再次触发。
     */
    void openDockSettings();

private:
    /**
     * @brief 把设置对话框写回的新设置应用到运行中的 dock。
     * @param before 改动前的设置（用来判断「改了什么」并做回滚）。
     * @param dialog 设置对话框（换肤后要同步它自己的配色、自启动失败要回填状态）。
     * @note **前提**：调用方必须先把新设置写进模型（`setSettings(next)`），本函数再读一次模型
     *       当作「改动后」；先调本函数会读到和 @p before 相同的内容而什么都不做。
     * @note 自启动是唯一写注册表的一步，失败会把模型里的值回滚成改动前的；失败时还会从设置
     *       对话框里弹一个模态警告。
     */
    void applyEditedSettings(const core::DockSettings& before, DockSettingsDialog& dialog);

    Context m_context;                 ///< 构造注入的协作者
    Callbacks m_callbacks;             ///< 窗口动作回调
    bool m_settingsDialogOpen{false};  ///< 设置窗口是否已经打开（全局热键会重入）
};
}  // namespace my_dock::ui
