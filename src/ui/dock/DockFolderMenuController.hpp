/**
 * @file   DockFolderMenuController.hpp
 * @brief  文件夹条目的列表菜单：展开 / 收起、子条目增删改移与「打开文件位置」。
 *
 * @details
 * Folder 条目（`core::ItemClass::Folder`）点开后是一个独立顶层窗口 `FolderMenu`。本类负责列表菜单
 * 的打开与子条目的增删改移；菜单对象本身归 `DockWindow` 所有，收起与拖放写入都由窗口完成：
 * - 展开 / 收起：再点一次同一个条目即收起（开关语义）；菜单归属按**条目 id** 记账，因为菜单
 *   打开期间 dock 顶层条目可能被插入 / 删除 / 重排，下标会指错条目。收起经注入的
 *   `closeFolderMenu` 回调交给 `DockWindow::closeFolderMenu()`（`dismiss()` + `deleteLater()`
 *   并置空）；打开另一个 Folder 前会先收起并销毁上一个菜单实例；
 * - 子条目命令：添加、编辑、删除、上移 / 下移与「打开文件位置」，写完模型后把最新子列表推回
 *   菜单，保证菜单上显示的内容与配置一致；
 * - 选择状态：菜单的 `stateChanged` 驱动放大冻结、取消待执行的隐藏与自动隐藏占用，收起时
 *   恢复自动隐藏；
 * - 拖入路径：菜单只把路径交回来，追加子项与落盘发生在
 *   `DockWindow::onFolderMenuPathsDropped()`，之后由窗口把新子列表推回菜单。
 *
 * 依赖与状态：
 * - 条目与设置的数据源、宿主窗口、自动隐藏状态机、当前皮肤与图标解析由构造函数注入，本类
 *   不创建全局对象、不取单例；
 * - 列表菜单指针（`FolderMenu*`）与它对应的条目 id 由 `DockWindow` 持有：绘制、放大与自动
 *   隐藏判定也要读它们，因此本类以引用读写窗口的成员，而不是自己持有；
 * - 需要窗口与既有命令配合的动作（收起菜单、落盘、按状态机排延迟隐藏、冻结 / 复位放大、取
 *   本帧条目矩形、当前停靠边、按条目 id 查下标、光标是否压在 dock 上、把拖入路径交回窗口，
 *   以及 children 为空时打开 target）经 `Callbacks` 注入，本类不直接依赖 `DockWindow`。
 *
 * @note 全部方法只在 GUI 线程调用：弹出菜单、对话框与子菜单 `exec()` 都要求 GUI 线程。
 * @warning children 为空的 Folder 不建菜单：有 target 时退回打开 target，没有则直接进入
 *          「添加子条目」，避免点击后既不显示菜单也没有任何反应。
 */
#pragma once

#include <QRect>
#include <QString>
#include <QStringList>
#include <Qt>
#include <functional>

class QWidget;

namespace my_dock::core
{
class DockModel;
struct DockItem;
}  // namespace my_dock::core

namespace my_dock::render
{
class SkinManager;
}  // namespace my_dock::render

namespace my_dock::win
{
class IconLoader;
}  // namespace my_dock::win

namespace my_dock::ui
{
class DockVisibilityController;
class FolderMenu;

/**
 * @brief 文件夹条目的列表菜单：展开、子条目命令与状态回调。
 */
class DockFolderMenuController final
{
public:
    /**
     * @brief 构造注入的协作者：全部由 `DockWindow` 持有，本类只借用。
     *
     * @note `folderMenu` / `folderMenuId` 是 `DockWindow` 成员的引用，所有者仍是窗口：
     *       绘制、放大与自动隐藏判定也在窗口侧读它们。
     */
    struct Context
    {
        core::DockModel& model;                ///< 条目与设置的数据源：子条目增删改与落盘
        QWidget& window;                       ///< 宿主窗口：菜单与对话框的父窗口、坐标换算与重绘
        FolderMenu*& folderMenu;               ///< 当前展开的文件夹列表菜单
        QString& folderMenuId;                 ///< 列表菜单对应的 Folder 条目 id（空串表示没有）
        DockVisibilityController& visibility;  ///< 自动隐藏状态机：菜单开着时不自动隐藏
        render::SkinManager& skin;             ///< 当前皮肤：列表菜单配色与子条目编辑器
        win::IconLoader& icons;                ///< shell 图标解析：列表菜单与子条目编辑器的图标
    };

    /**
     * @brief 需要窗口与既有命令配合执行的动作（本类不发信号，直接回调）。
     * @note `openTarget` 是 children 为空的 Folder 退回打开 target 的出口，实现仍在
     *       `DockSystemActions`；其余字段都转发到窗口注入的同一条实现。
     */
    struct Callbacks
    {
        std::function<void()> scheduleHide;                              ///< 按状态机排一次延迟隐藏
        std::function<void()> saveItems;                                 ///< 把当前条目写回配置
        std::function<void()> closeFolderMenu;                           ///< 收起并销毁列表菜单
        std::function<void(const QStringList&)> folderMenuPathsDropped;  ///< 列表菜单收到拖入路径
        std::function<bool()> cursorOverDock;                            ///< 光标是否压在 dock 上
        std::function<void()> freezeMagnify;                             ///< 放大强度立刻归零
        std::function<void()> resetMagnify;                              ///< 放大归零后重算本帧版面
        std::function<QRect(qsizetype)> frameItemRect;           ///< 本帧条目矩形（窗口局部）
        std::function<qsizetype(const QString&)> itemIndexById;  ///< 按条目 id 查下标
        std::function<Qt::Edge()> dockEdge;                      ///< 当前停靠边
        std::function<void(const core::DockItem&)> openTarget;   ///< 打开条目目标（空菜单的回退）
    };

    /**
     * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
     * @param context 协作者集合。
     */
    explicit DockFolderMenuController(Context context);

    DockFolderMenuController(const DockFolderMenuController&) = delete;
    DockFolderMenuController& operator=(const DockFolderMenuController&) = delete;

    /**
     * @brief 注入窗口动作回调（构造后设置一次）。
     * @param callbacks 回调集合。
     */
    void setCallbacks(Callbacks callbacks);

    /**
     * @brief 打开 / 收起 Folder 条目对应的列表菜单。
     * @param item Folder 条目。
     * @param index 条目在主列表中的下标，用于定位弹出锚点。
     * @note 开关语义：该条目的菜单已经开着时再点一次 = 收起并退出「选择状态」。
     * @note children 为空时退回打开 target（旧配置），空菜单则进入「添加子条目」。
     */
    void openFolderEntry(const core::DockItem& item, qsizetype index);

    /**
     * @brief 弹出「添加子条目」对话框，成功后写入 dock.json 并刷新。
     * @param folderIndex Folder 条目在主列表中的下标；越界直接返回。
     */
    void addChildItem(qsizetype folderIndex);

    /**
     * @brief 弹出「删除子条目」子菜单，选中后写入 dock.json 并刷新。
     * @param folderIndex Folder 条目在主列表中的下标；越界或没有子项时直接返回。
     */
    void removeChildItem(qsizetype folderIndex);

    /**
     * @brief 把某个 Folder 的最新子列表推给打开中的列表菜单。
     * @param folderIndex Folder 在主列表中的下标。
     * @note 菜单必须还属于这个 Folder（按 id 比对）：菜单打开期间顶层条目可能被插入 / 删除 / 重排。
     */
    void refreshFolderMenu(qsizetype folderIndex);

    /**
     * @brief 列表菜单显示状态变化：进入 / 退出「选择状态」。
     * @param active true 表示菜单刚展开，false 表示已收起。
     * @note 进入：放大瞬间归零（图标位置固定、菜单锚点不漂）、取消待执行的隐藏、
     *       通知可见性控制器「菜单开着不自动隐藏」。
     * @note 退出：恢复自动隐藏；指针已不在 dock 上就重新排一次隐藏，放大强度留在 0，
     *       等下一次鼠标移动重新拉起。
     */
    void onFolderMenuStateChanged(bool active);

    /**
     * @brief 列表菜单「添加子条目…」：弹出子条目编辑器，保存后刷新菜单。
     */
    void onFolderMenuChildAdd();

    /**
     * @brief 列表菜单「图标设置…」：按子条目 id 打开子条目编辑器。
     * @param childId 子条目 id。
     */
    void onFolderMenuChildEdit(const QString& childId);

    /**
     * @brief 列表菜单「删除子条目」。
     * @param childId 子条目 id。
     */
    void onFolderMenuChildRemove(const QString& childId);

    /**
     * @brief 列表菜单「上移 / 下移」。
     * @param childId 子条目 id。
     * @param delta -1 上移、+1 下移。
     */
    void onFolderMenuChildMove(const QString& childId, qint32 delta);

    /**
     * @brief 列表菜单「打开文件位置」。
     * @param childId 子条目 id。
     */
    void onFolderMenuChildReveal(const QString& childId);

private:
    Context m_context;      ///< 构造注入的协作者
    Callbacks m_callbacks;  ///< 窗口动作回调
};
}  // namespace my_dock::ui
