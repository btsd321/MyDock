/**
 * @file   LaunchPadController.hpp
 * @brief  启动台协调者：用户条目模型、窗口生命周期与落盘集中在这里。
 *
 * @details
 * 启动台改成「用户自己维护图标」之后，这里不再有后台索引扫描：
 * - `open()`：首次调用时从 `launchpad-items.json` 读条目、建窗并显示；之后只是刷新 + 重新定位；
 * - `refresh()`：条目变化后让窗口重建视图（窗口隐藏时只标脏，下次 showEvent 自己刷）；
 * - `save()`：把条目写回配置文件（窗口关闭、程序退出、条目增删改后调用）；
 * - `addFromDockItem()` / `addFromPaths()`：把应用中心选中的条目、外部拖入的本地路径变成用户条目。
 *
 * 窗口只认 `launcher::LaunchPadSource` 接口，本类把 `launcher::LaunchPadItems` 交给它；
 * 条目增删改、图标设置都在本类完成，窗口只负责发出「用户想做什么」的信号。
 *
 * @note 控制器拥有启动台窗口（无父对象，析构时 hide + delete）；对外只通过 `closed()`
 *       通知 dock 恢复自动隐藏，不反向依赖 DockWindow。
 * @note 配色来自 `render::SkinSpec`，由 DockWindow 在换肤时通过 setSkin() 下发；
 *       窗口尚未创建时先暂存，建窗后立刻套用。
 */
#pragma once

#include <QObject>
#include <QStringList>
#include <memory>

#include "core/DockItem.hpp"
#include "launcher/LaunchPadItems.hpp"
#include "launcher/LaunchPadItemsStore.hpp"
#include "launcher/LaunchPadModel.hpp"
#include "render/Skin.hpp"
#include "render/SkinLoader.hpp"
#include "wallpaper/client/WallpaperHostSupervisor.hpp"

namespace my_dock::ui
{
struct LaunchPadControllerTestApi;  ///< 用例专用入口（tests/support/ui/launchpad/）
class LaunchPadSettingsDialog;
class LaunchPadWindow;

/**
 * @brief 启动台协调者，见文件头说明。
 */
class LaunchPadController : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造协调者；此时不读配置、不建窗口。
     * @param parent 父对象，默认由 DockWindow 按值持有。
     */
    explicit LaunchPadController(QObject* parent = nullptr);

    /**
     * @brief 析构：隐藏并销毁窗口，退出前落盘一次条目。
     * @note 不调用 close()：那会发出 closed() 并在正在析构的对象上重排自动隐藏。
     */
    ~LaunchPadController() override;

    /**
     * @brief 打开启动台：首次调用读条目并建窗，之后直接复用窗口。
     */
    void open();

    /**
     * @brief 预热启动台（建窗、索引、图标缓存、背景层绑定），不显示窗口。
     * @note dock 启动时调用；重复调用无副作用。
     */
    void prewarm();

    /**
     * @brief 关闭启动台（Alt+Q 第二次按下时走这里）。
     * @note 走窗口的 close()，与 Esc 同一条路径：发出 closed() 让 dock 恢复自动隐藏。
     */
    void close();

    /**
     * @brief 让窗口按当前条目重建视图。
     * @note 窗口可见时立即刷新；隐藏时只标脏，下次显示自然刷新。
     */
    void refresh();

    /**
     * @brief 是否处于「占用中」：窗口正在显示。dock 的自动隐藏在此期间被抑制。
     * @return 窗口可见返回 true。
     */
    bool isActive() const;

    /**
     * @brief 应用皮肤配色：窗口已创建时立即生效，未创建时暂存到下次建窗。
     * @param skin 当前皮肤（已叠加用户覆盖）。
     */
    void setSkin(const render::SkinSpec& skin);

    /**
     * @brief 设置 dock 当前停靠边，启动台据此决定滑入/滑出方向。
     * @param edge dock 所在屏幕边。
     */
    void setDockEdge(Qt::Edge edge);

    /**
     * @brief 设置软件绘制帧率（30/60/90/120），同步启动台入场与拖入让位定时器。
     * @param fps 绘制帧率；窗口未建时暂存，建窗后下发。
     */
    void setRenderFps(qint32 fps);

    /**
     * @brief 正常关闭壁纸辅助进程（发 `host.shutdown`，立即返回）。
     * @note dock 退出时调用；辅助进程从未拉起过时为空操作。
     */
    void shutdownWallpaperHost();

    /**
     * @brief 把用户条目写回配置文件。
     * @note 从未成功读取过配置时直接返回，避免用空集合覆盖用户手改的文件。
     */
    void save();

    /**
     * @brief 把 dock 添加窗口选中的条目加进启动台。
     * @param item dock 条目（取名称、目标与图标；类型信息不参与，启动台只存可启动条目）。
     * @note 「添加图标」复用 dock 的应用中心，选完由那里发 itemChosen，再交给本函数转换。
     * @return 条目已加入返回 true；目标为空（分隔符、内建功能等点不开的条目）返回 false。
     */
    bool addFromDockItem(const core::DockItem& item);

    /**
     * @brief 把外部拖入的本地路径加进启动台（桌面 / 资源管理器拖文件或快捷方式）。
     * @param paths 拖入的本地路径列表（窗口已用 UrlDropHandler 判过存在性，这里再按条目去重）。
     * @param insertionIndex 插入下标：新条目出现在当前第几个条目之前（0 起）；
     *        -1 或超出条目数表示追加到末尾。
     * @return 至少加入一条返回 true；全部路径不可用 / 与已有条目重复时返回 false。
     *
     * @details
     * - 逐个路径调 `win::describeDroppedPath()` 判定类别（目录 / .lnk / .url / 普通文件），
     *   再交给 `launcher::makeLaunchPadItemFromDropped()` 成条目；
     * - 去重按 `core::droppedTargetKey()`（大小写与分隔符归一）：同一个应用拖两次不会出现两个图标；
     * - 插入位置用 `LaunchPadItems::moveItemToSlot()` 实现：`addItem()` 先把新条目排到末尾，
     *   再把它挪到「插入下标处那个条目」的槽位，目标格到原格之间的条目各前移一格，
     *   因此「拖到第 k 格就出现在第 k 个」；
     * - 至少成功一条才 `save()` + `refresh()` + 发 `entriesChanged()`，失败的路径不落盘。
     *
     * @note `insertionIndex` 按模型条目顺序解释；启动台搜索过滤生效时窗口给出的是过滤结果
     *       下标，与模型下标不一致（窗口此时也在重建视图时清空了搜索），属于已知的边角情况。
     */
    bool addFromPaths(const QStringList& paths, qint32 insertionIndex = -1);

    /**
     * @brief 把外部拖入的本地路径加进启动台，落在**最小的空白网格槽位**。
     * @param paths 拖入的本地路径列表（去重口径与 addFromPaths 相同）。
     * @return 至少加入一条返回 true；全部路径不可用 / 与已有条目重复时返回 false。
     *
     * @details
     * 服务「从 dock 的启动台图标拖入应用」：用户拖到图标上时并不知道也不关心「第几个」，
     * 合理的落位是网格里第一个空格子（启动台允许中间留空，见 LaunchPadItems 的槽位说明）。
     * 与 `addFromPaths(paths, index)` 的区别只有落位：那条路径出现在指定下标之前，这条填空白格。
     * 一次拖入多个文件时，后一个接着填下一个空格，顺序与拖拽列表一致。
     */
    bool addFromPathsAtFirstFreeSlot(const QStringList& paths);

    /**
     * @brief 当前条目数量（用例与日志用）。
     * @return 条目数。
     */
    qsizetype itemCount() const;

#ifdef MYDOCK_TESTING
    // 用例专用接口收在 LaunchPadControllerTestApi（tests/support/ui/launchpad/）。
    friend struct LaunchPadControllerTestApi;
#endif

signals:
    /**
     * @brief 启动台窗口已关闭。
     * @note 接收方需要推迟一轮事件循环再安排 dock 的自动隐藏。
     */
    void closed();

    /**
     * @brief 条目集合发生变化（增删改），接收方可据此刷新自动隐藏判定。
     */
    void entriesChanged();

    /**
     * @brief 窗口请求打开「添加图标」窗口。
     * @note 具体弹哪个窗口由 dock 决定（复用应用中心），控制器不创建添加窗口。
     */
    void addIconRequested();

private:
    /**
     * @brief 新条目的落位方式。
     */
    enum class Placement : qint32
    {
        AtInsertionIndex,  ///< 落在第 insertionIndex 个条目之前（从启动台窗口拖入时用）
        FirstFreeSlot,     ///< 落在最小的空白网格槽位（从 dock 的启动台图标拖入时用）
    };

    /**
     * @brief addFromPaths / addFromPathsAtFirstFreeSlot 的共同实现。
     * @param paths 待处理的本地路径。
     * @param insertionIndex 插入下标，只在 Placement::AtInsertionIndex 时有意义（-1 表示末尾）。
     * @param placement 落位方式。
     * @return 至少加入一条返回 true。
     */
    bool addPaths(const QStringList& paths, qint32 insertionIndex, Placement placement);

    /**
     * @brief 确保条目模型存在并只读一次配置文件。
     */
    void ensureItems();

    /**
     * @brief 确保窗口存在：建窗、接入信号、下发皮肤。
     */
    void ensureWindow();

    /**
     * @brief 把窗口信号接到控制器（生命周期、条目动作、设置面板三组）。
     */
    void connectWindow();

    /// @brief 关闭与启动完成这类生命周期信号。
    void connectWindowLifecycle();

    /// @brief 条目相关动作：删除、拖动换位、图标设置、添加图标。
    void connectWindowEntryActions();

    /// @brief 设置面板：创建 / 复用 / 滑出，以及面板内的设置改动落盘。
    void connectWindowSettings();

    /**
     * @brief 把接口条目转回可编辑的用户条目（按 id 找回 iconIndex 等接口之外的字段）。
     * @param entry 窗口发来的条目副本。
     * @return 对应的用户条目；找不到时用 entry 的可见字段兜底。
     */
    launcher::LaunchPadItem toItem(const launcher::LaunchEntry& entry) const;

    std::unique_ptr<launcher::LaunchPadItems> m_items;  ///< 用户条目模型（身份全程不变）
    launcher::LaunchPadItemsStore m_store;              ///< 条目配置文件读写器
    /// 壁纸辅助进程监督者：第一次需要视频 / 场景背景时才创建；声明在窗口之前，
    /// 保证窗口里的远程播放器先于它销毁
    std::unique_ptr<wallpaper::WallpaperHostSupervisor> m_wallpaperHost;
    std::unique_ptr<LaunchPadWindow> m_window;  ///< 启动台窗口（独占）
    Qt::Edge m_dockEdge{Qt::BottomEdge};        ///< dock 停靠边（启动台动画方向）
    /// 软件绘制帧率（30/60/90/120）：建窗时下发给窗口
    qint32 m_renderFps{60};
    /// 设置面板（非模态、贴启动台左侧滑入滑出）；启动台关闭时一并销毁
    std::unique_ptr<LaunchPadSettingsDialog> m_settingsDialog;
    /// 配置是否成功读过：读失败时不落盘，避免用空集合覆盖用户文件
    bool m_loaded{false};

    /// 当前皮肤；默认取内置 Default，建窗时下发给窗口，换肤时也下发给已存在的窗口
    render::SkinSpec m_skin = render::SkinLoader::defaultSpec();
};
}  // namespace my_dock::ui
