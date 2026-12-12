/**
 * @file   DockSystemActions.hpp
 * @brief  Dock 的系统动作处理：条目打开 / 添加 / 删除、应用中心与设置窗口。
 *
 * @details
 * 右键菜单的结构由 `DockMenuBuilder` 按 `DockAction` 动作表决定，本类只处理「动作被触发之后」
 * 的命令：
 * - 条目层面：打开命中条目（Folder 展开子菜单、回收站、电源、启动台、小部件各自分派）、
 *   自定义添加文件 / 文件夹、删除条目，以及统一写回模型的出口；
 * - 窗口层面：应用中心、图标设置、Dock 设置与设置回写。
 *
 * 三族命令由协作者承担，本类为仍在调用的入口保留一行转发：
 * - 桌面图标的显隐（Alt+I 切换、偏好的立即落盘、按偏好隐藏与退出 / 注销时的恢复）在
 *   `DockDesktopIconsController`；
 * - 电源动作、开机自启与 Windows 设置入口在 `DockPowerActions`；
 * - 文件夹条目的列表菜单（展开 / 收起、子条目增删改移与「打开文件位置」）在
 *   `DockFolderMenuController`。
 *
 * 依赖与状态：
 * - 协作者全部由构造函数注入（模型、皮肤、图标加载器、桌面图标、回收站、启动台与可见性状态机），
 *   本类不创建全局对象、不取单例；三个协作者用这里的引用在本类里构造；
 * - 需要窗口配合的动作（落盘、重算几何、重绘、隐藏排队、放大归零、菜单图标等）经 `Callbacks` 注入；
 * - 本类自己持有设置对话框的打开标记；文件夹列表菜单的指针与对应条目 id 由 `DockWindow` 持有
 *   （绘制、放大与自动隐藏判定也要读它），本类按引用读写并转交给 `DockFolderMenuController`。
 *
 * @note 全部成员函数只在 GUI 线程调用：对话框、菜单、shell 与注册表操作都要求 GUI / STA 线程。
 * @warning 电源动作会真的让系统进入睡眠、注销、重启或关机，用例与本地调试不要走到那条路径。
 */
#pragma once

#include <QIcon>
#include <QList>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <functional>

#include "core/DockItem.hpp"
#include "ui/common/MenuActionIcons.hpp"
#include "ui/dock/DockDesktopIconsController.hpp"
#include "ui/dock/DockFolderMenuController.hpp"
#include "ui/dock/DockPowerActions.hpp"
#include "widgets/host/WidgetTypes.hpp"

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

namespace my_dock::win
{
class DesktopIconsGuard;
class IconLoader;
class RecycleBinMonitor;
}  // namespace my_dock::win

namespace my_dock::ui
{
class DockSettingsDialog;
class DockVisibilityController;
class FolderMenu;
class LaunchPadController;

/**
 * @brief dock 的系统动作处理器。
 */
class DockSystemActions final
{
public:
    /**
     * @brief 构造注入的协作者：全部由 `DockWindow` 持有，本类只借用。
     *
     * @note `folderMenu` / `folderMenuId` 是 `DockWindow` 成员的引用：菜单指针与条目 id 的
     *       读写集中在本类与 `DockFolderMenuController`，但绘制、放大与自动隐藏判定也在
     *       窗口侧读它们，因此所有者仍是窗口。
     */
    struct Context
    {
        core::DockModel& model;                ///< 条目与设置的数据源
        QWidget& window;                       ///< 宿主窗口：对话框父窗口、坐标换算与重绘
        FolderMenu*& folderMenu;               ///< 当前展开的文件夹列表菜单
        QString& folderMenuId;                 ///< 列表菜单对应的 Folder 条目 id（空串表示没有）
        DockVisibilityController& visibility;  ///< 自动隐藏状态机：模态占用与延迟隐藏
        render::SkinManager& skin;             ///< 当前皮肤与可用皮肤列表
        win::IconLoader& icons;                ///< shell 图标解析（对话框预览与列表菜单）
        win::DesktopIconsGuard& desktopIcons;  ///< 桌面图标的显隐与标记（交给桌面图标控制器）
        win::RecycleBinMonitor& recycleBin;    ///< 回收站空 / 满状态
        LaunchPadController& launchPad;        ///< 启动台的打开 / 收起与条目写入
    };

    /**
     * @brief 需要窗口配合执行的动作（本类不发信号，直接回调）。
     * @note `endPress` 与 `actionIcon` 只服务电源菜单，`setCallbacks()` 里转给
     *       `DockPowerActions`，其余命令不读它们。
     * @note `scheduleHide` / `folderMenuPathsDropped` / `cursorOverDock` / `freezeMagnify` /
     *       `resetMagnify` / `frameItemRect` / `itemIndexById` / `dockEdge` 只服务列表菜单，
     *       与 `closeFolderMenu` 一起转给 `DockFolderMenuController`（`closeFolderMenu`
     *       删除条目时仍由本类使用）。
     */
    struct Callbacks
    {
        std::function<void()> endPress;                       ///< 结束按下 / 拖拽状态
        std::function<void()> scheduleHide;                   ///< 按状态机排一次延迟隐藏
        std::function<void()> scheduleHideUnlessUnderMouse;   ///< 光标不在窗口上时排隐藏
        std::function<void()> saveItems;                      ///< 把当前条目写回配置
        std::function<void()> updateScreenGeometry;           ///< 按条目数与屏幕重算几何
        std::function<void()> warmIconCache;                  ///< 预热图标位图缓存
        std::function<void()> applySettings;                  ///< 应用布局 / 行为 / 帧率设置
        std::function<void(qint32)> applyFrameRate;           ///< 只应用绘制帧率
        std::function<void()> refreshWorkAreaReservation;     ///< 重算工作区预留（AppBar）
        std::function<void(qsizetype)> updateHover;           ///< 切换悬停下标（-1 收起）
        std::function<void(bool)> revealIfAutoHideTurnedOff;  ///< 关掉自动隐藏时唤出
        std::function<void()> scheduleSettingsSave;           ///< 延迟落盘设置
        std::function<void()> registerGlobalHotkeys;          ///< 重新注册全局热键
        std::function<void()> releaseGlobalHotkeys;           ///< 释放全部全局热键
        std::function<QIcon(MenuAction)> actionIcon;          ///< 菜单动作图标（已染色）
        std::function<bool(widgets::WidgetType, bool)> showOrCreateWidget;  ///< 小部件显隐 / 新建
        std::function<void(const QString&)> showTransientHint;              ///< 弹一条非模态提示
        std::function<void()> closeFolderMenu;                              ///< 收起并销毁列表菜单
        std::function<void(const QStringList&)> folderMenuPathsDropped;  ///< 列表菜单收到拖入路径
        std::function<bool()> cursorOverDock;                            ///< 光标是否压在 dock 上
        std::function<void()> freezeMagnify;                             ///< 放大强度立刻归零
        std::function<void()> resetMagnify;                              ///< 放大归零后重算本帧版面
        std::function<QRect(qsizetype)> frameItemRect;           ///< 本帧条目矩形（窗口局部）
        std::function<qsizetype(const QString&)> itemIndexById;  ///< 按条目 id 查下标
        std::function<Qt::Edge()> dockEdge;                      ///< 当前停靠边
    };

    /**
     * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
     * @param context 协作者集合。
     */
    explicit DockSystemActions(Context context);

    DockSystemActions(const DockSystemActions&) = delete;
    DockSystemActions& operator=(const DockSystemActions&) = delete;

    /**
     * @brief 注入窗口动作回调（构造后设置一次）。
     * @param callbacks 回调集合。
     * @note 三个协作者要的回调随之接上：桌面图标控制器只取 `showTransientHint`，
     *       电源动作处理器取 `endPress` / `scheduleHideUnlessUnderMouse` / `actionIcon` /
     *       `showTransientHint`，文件夹列表菜单控制器取列表菜单用的那几条与 `openTarget`，
     *       都转发到窗口注入的同一批回调。
     */
    void setCallbacks(Callbacks callbacks);

    // ---- 应用中心、图标设置与 Dock 设置 ----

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

    // ---- 电源与系统设置（实现在 DockPowerActions，这里只转发仍在调用的入口） ----

    /**
     * @brief 弹出电源菜单（锁定 / 睡眠 / 注销 / 重启 / 关机）。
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
     */
    void openSystemSettings();

    // ---- 开机自启（实现在 DockPowerActions，这里只转发仍在调用的入口） ----

    /**
     * @brief 让注册表里的自启动项与当前设置一致（启动时与打开设置窗口前各调用一次）。
     * @param error 可选错误输出，失败时的中文原因。
     * @return 配置为开且写入成功、或配置为关且删除成功（本来就没有也算）返回 true；
     *         注册表读写失败或配置未加载成功返回 false。
     * @note 主要用途是「程序换过目录」后把注册表里的旧路径改写成当前 exe；配置为关时
     *       顺便清掉遗留值。配置文件读失败时**不做任何改动**。
     */
    bool syncAutoStart(QString* error = nullptr);

    /**
     * @brief 采纳 MSI 安装向导写入的一次性自启动选项（`InstallerAutoStart`）。
     * @param error 可选错误输出，采纳失败时的中文原因。
     * @return 没有该值、采纳成功或丢弃了无效值时返回 true；配置未加载成功或读值 /
     *         落盘 / 删值失败返回 false。
     * @note 启动时必须在 `syncAutoStart()` 之前调用：否则对账会按配置里的旧值删掉安装器
     *       刚写的 Run 值。配置读失败时既不采纳也不删除注册表值。
     */
    bool adoptInstallerOptions(QString* error = nullptr);

    // ---- 条目层面的命令 ----

    /**
     * @brief 直接打开命中的条目（不弹子 dock）。
     * @param index 条目下标；越界直接返回。
     * @note Folder 条目走 `launchItem()` 的展开路径；回收站 / 电源 / 启动台沿用其原有分派。
     */
    void openItem(qsizetype index);

    /**
     * @brief 弹出文件选择框，把选中的 exe / lnk / 其他文件添加为 App 条目。
     */
    void addCustomIcon();

    /**
     * @brief 弹出 Qt 非原生的文件夹选择框，把选中的目录添加为文件夹快捷图标。
     * @note 只记录目录路径（`ItemClass::Folder` + 空 children），点击时用资源管理器打开；
     *       不扫描目录内容、不生成子条目。
     */
    void addFolderShortcut();

    /**
     * @brief 判断条目是否允许从 dock 上删除。
     * @param index 条目下标。
     * @return 下标有效就返回 true（所有条目都可删）；越界返回 false。
     */
    bool isItemDeletable(qsizetype index) const;

    /**
     * @brief 删除命中的条目（立即生效，不弹确认框）。
     * @param index 条目下标。
     * @note 只有 `isItemDeletable()` 为真的条目才会走到这里；删掉最后一条会恢复默认图标集。
     */
    void deleteItem(qsizetype index);

    /**
     * @brief 把新的条目列表写回模型并刷新几何与图标缓存（增删改条目的统一出口）。
     * @param items 新列表。
     * @param iconsChanged true 表示图标键（target / iconPath）可能变化，需要重新预热。
     * @note 顺序固定为「setItems → 落盘 → 重算几何 → 预热图标 → 重绘」；抽成一处，
     *       避免新增动作时漏掉其中的某一步。
     */
    void applyItems(QList<core::DockItem> items, bool iconsChanged);

    /**
     * @brief 启动条目对应的目标。
     * @param item 待启动的条目。
     * @param index 条目在主列表中的下标（Folder 展开时用作锚点）。
     * @note 按 `ItemClassTraits` 的能力表判定可启动性，再按条目类型分派。
     */
    void launchItem(const core::DockItem& item, qsizetype index);

    /**
     * @brief 打开条目对应的目标：本地目标优先前置已运行的窗口，否则启动它。
     * @param item 待打开的条目。
     * @note 本地路径走 `win::openPathPreferRunning()`：命中已运行应用的窗口就前置；否则 shell
     *       启动，再失败退回系统默认关联。本地目标的启动与默认关联都失败时弹一条非模态提示。
     * @note URI 类目标（`shell:` / `ms-settings:` / URL）按原样交给系统按协议处理。
     */
    void openTarget(const core::DockItem& item);

    // ---- 启动台与应用中心入口 ----

    /**
     * @brief 切换全屏启动台：未打开时打开，已打开时关闭。
     * @note 打开期间不允许 dock 自动隐藏：启动台会铺满光标所在屏幕，鼠标必然离开 dock。
     */
    void openLaunchPad();

    /**
     * @brief 自测用的启动台切换入口（`MYDOCK_AUTOTEST_LAUNCHPAD_MS` 有值时由 main() 调用）。
     */
    void openLaunchPadForDiagnostics();

    /**
     * @brief 打开应用中心并把选中的条目写进启动台（启动台的「添加图标」）。
     * @note 与 `openAppCenter()` 共用同一个对话框，区别只在 itemChosen 的去向。
     */
    void openAppCenterForLaunchPad();

    /**
     * @brief 让系统弹确认框后清空回收站；结束后刷新空 / 满状态供右键菜单判断可用性。
     */
    void emptyRecycleBin();

    // ---- 文件夹列表菜单（实现在 DockFolderMenuController，这里只转发仍在调用的入口） ----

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

    // ---- 桌面图标（实现在 DockDesktopIconsController，这里只转发仍在调用的入口） ----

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
    Context m_context;                                    ///< 构造注入的协作者
    DockPowerActions m_powerActions;                      ///< 电源动作、开机自启与系统设置入口
    DockDesktopIconsController m_desktopIconsController;  ///< 桌面图标的显隐命令
    DockFolderMenuController m_folderMenuController;      ///< 文件夹条目的列表菜单
    Callbacks m_callbacks;                                ///< 窗口动作回调
    bool m_settingsDialogOpen{false};  ///< 设置窗口是否已经打开（全局热键会重入）
};
}  // namespace my_dock::ui
