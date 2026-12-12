/**
 * @file   DockWindow_p.hpp
 * @brief  `DockWindow` 的内部实现头：成员状态与需要依赖注入的协作对象。
 *
 * @details
 * 只允许 `DockWindow` 自己的实现文件包含（`DockWindow*.cpp`），不是公开接口的一部分。
 * 公开头 `DockWindow.hpp` 只留窗口语义、公开入口、常量与一个指向本结构的指针。
 *
 * 这样拆的收益：新增协作对象或调整成员类型只需改这个内部头，包含 `DockWindow.hpp` 的
 * 翻译单元不必重新解析皮肤、宿主与 Win32 那些依赖的头；公开面也不会随成员增加而膨胀。
 *
 * @note 成员声明顺序即构造与析构顺序，其中几处是**刻意**的：
 * - `m_iconCache` 在 `m_iconLoader` 之后（构造时用后者初始化）；
 * - `m_hoverPreview` 在 `m_thumbnail` / `m_tipTimer` / `m_previewTimer` 之后；
 * - `m_itemPainter` 在它注入的六个成员之后；
 * - `m_widgetHost` **必须最后**：成员按逆序析构，它的析构会结束宿主进程并可能再发状态变化，
 *   那时上面所有成员（皮肤、模型、探针）必须仍然有效。
 */
#pragma once

#include "ui/dock/DockWindow.hpp"

#include <QHash>
#include <QPointer>
#include <QPropertyAnimation>
#include <QScopedPointer>
#include <QSet>
#include <QTimer>
#include <QtMath>
#include "core/DockModel.hpp"
#include "dock/DockLayout.hpp"
#include "dock/MagnifyLayout.hpp"
#include "render/SkinManager.hpp"
#include "render/SkinPainter.hpp"
#include "ui/common/FrameTimingProbe.hpp"
#include "ui/common/IconWarmCache.hpp"
#include "ui/common/MagnifyAnimator.hpp"
#include "ui/dialogs/DockSettingsDialog.hpp"
#include "ui/dock/DockAppearanceSync.hpp"
#include "ui/dock/DockDropController.hpp"
#include "ui/dock/DockFramePacer.hpp"
#include "ui/dock/DockHoverPreview.hpp"
#include "ui/dock/DockItemPainter.hpp"
#include "ui/dock/DockSystemActions.hpp"
#include "ui/dock/DockVisibilityController.hpp"
#include "ui/dock/DockWidgetHost.hpp"
#include "ui/dock/DockWorkAreaController.hpp"
#include "ui/dock/ThumbnailView.hpp"
#include "ui/launchpad/LaunchPadController.hpp"
#include "win/input/RunningApps.hpp"
#include "win/shell/DesktopIconsGuard.hpp"
#include "win/shell/IconLoader.hpp"
#include "win/shell/RecycleBin.hpp"

namespace my_dock::ui
{

class DockWindow::Private
{
public:
    /**
     * @brief 构造：按声明顺序初始化需要依赖的成员，其余成员按默认值构造。
     * @param owner 宿主窗口，协调器的 Context 与窗口动作回调需要它。
     */
    explicit Private(DockWindow* owner);

    /**
     * @brief 析构：先摘掉会在成员销毁期间回调的钩子，再让成员按逆序析构。
     */
    ~Private();

    DockWindow* const q;  ///< 宿主窗口（非拥有）

    core::DockModel m_model;    ///< 条目数据与配置路径
    dock::DockLayout m_layout;  ///< 条目几何布局（尺寸参数来自当前皮肤）
    /// 上一次应用皮肤时使用的版面参数：用于判断换肤是否需要重算几何
    dock::DockLayout::Metrics m_layoutMetrics;
    bool m_layoutMetricsValid{false};  ///< m_layoutMetrics 是否已填入有效值
    /// 上一次应用版面时使用的停靠边：改「停靠位置」时必须重算几何，否则窗口留在旧边上
    Qt::Edge m_layoutEdge{Qt::BottomEdge};
    /// dock 所属屏幕：自动隐藏时窗口会滑到屏幕外（可能落到相邻屏），不能再用窗口屏幕反推
    QPointer<QScreen> m_screen;
    /// 皮肤加载失败只提示一次：applySkin() 每次设置变化都会跑，重复提示会刷屏
    bool m_skinErrorShown{false};

    /// 上一次应用的「自动隐藏」取值：用它识别「由开切关」的那一刻
    bool m_lastAutoHide{true};
    /// 当前这次可见是否由贴边唤出：为真时贴边轮询负责「光标离开保持区就收起」；
    /// 热键 / 菜单 / 二次启动唤出时为假，何时收起由用户的鼠标进出决定
    bool m_edgeRevealed{false};
    render::SkinManager m_skinManager;  ///< 当前皮肤与热加载（配色、内边距、运行点都从这里读）
    render::SkinPainter m_skinPainter;  ///< 皮肤绘制器：背景位图缓存与各部件绘制
    win::IconLoader m_iconLoader;       ///< shell 图标解析
    /// 图标位图预热缓存（与启动台共用同一实现）：键规则、DPR 失效与负缓存都收在里
    IconWarmCache m_iconCache;
    DockWorkAreaController m_workArea;  ///< 工作区预留（仅在关闭自动隐藏时启用）
    /// 桌面图标显隐与「由 dock 隐藏」标记：Alt+I 切换与退出 / 启动时的恢复都经过它
    win::DesktopIconsGuard m_desktopIcons;
    win::RecycleBinMonitor m_recycleBin;    ///< 回收站空 / 满监听，只在配置含回收站条目时启动
    win::RunningAppsMonitor m_runningApps;  ///< 可切换窗口监听，驱动运行指示
    ThumbnailView m_thumbnail;              ///< 悬停时显示的 DWM 窗口预览条
    FolderMenu* m_folderMenu{nullptr};      ///< 当前展开的文件夹子 dock（nullptr 表示无）
    /// 当前展开的 FolderMenu 对应的 Folder **条目 id**（空串表示没有打开）。
    /// 不用下标：菜单打开期间 dock 顶层条目可能被插入 / 删除 / 重排，下标会指错条目
    QString m_folderMenuId;
    /// 启动台协调者：模型、窗口、后台索引与落盘的唯一所有者
    LaunchPadController m_launchPad;
    /// 是否已排过一次性启动台预热（每个 DockWindow 实例各自一次）
    bool m_launchPadPrewarmScheduled{false};
    QHash<QString, QString> m_targetKeys;  ///< target → 进程路径键缓存（.lnk 只解析一次）
    QSet<QString> m_runningTargets;        ///< 当前处于运行中的条目 target
    QString m_systemRootKey;               ///< %SystemRoot% 的路径键，用于系统工具的文件名兜底
    qsizetype m_hoverIndex{-1};            ///< 当前悬停图标下标，-1 表示无
    qint32 m_cursorMain{-1};               ///< 光标主轴坐标（窗口局部，拖拽落点用），-1 表示无
    /// 悬停放大动画器：弹簧平滑光标位置与放大强度，updated() 每帧驱动 updateMagnifyFrame()
    MagnifyAnimator m_magnify;
    /// 放大内核的静态输入（逐条目宽度、间距、基准尺寸）：条目或版面变化时重建
    dock::MagnifyInput m_magnifyInput;
    /// 本帧放大结果（逐项倍率 / 位移 / 两端增长）：每帧复用同一份容器，绘制只读它
    dock::MagnifyLayout m_frameLayout;
    /// 本帧窗口相对静止矩形沿主轴移动的像素（= 起点侧增长量，取整后）：绘制与命中都要补上
    qint32 m_frameLeadingShift{0};
    /// 最近一次指针的**屏幕坐标**：放大光标按静止矩形换算，与「窗口变长后局部坐标漂移」
    /// 彻底解耦（局部坐标会随 m_frameLeadingShift 变，用它反推峰值会偏一个 leading）
    QPoint m_lastPointerGlobal;
    /// m_lastPointerGlobal 是否有效（收到过 mouse move / enter）
    bool m_magnifyPointerValid{false};
    /// 外部拖入结束后延迟恢复放大：等让位偏移收敛、额外槽收回再放行
    bool m_resumeMagnifyAfterDrop{false};
    qsizetype m_pressIndex{-1};    ///< 左键按下时的图标下标，-1 表示未按下
    QPoint m_pressPosition;        ///< 左键按下位置，用于拖拽阈值判定
    bool m_dragging{false};        ///< 是否已进入拖拽排序
    bool m_dragCommitting{false};  ///< 正在提交落位：此时 endPress 不清让位偏移
    /// 拖动期间的目标落点（-1 表示无）。拖动中**不改数据顺序**，只按它在绘制里平移让位，
    /// 松手才真正提交顺序
    qsizetype m_dragTarget{-1};
    /// 拖动期间光标在主轴上的位置，用于让被拖图标跟随手指
    qint32 m_dragCursorMain{-1};
    bool m_mouseGrabbed{false};  ///< 是否已 grabMouse（保证窗口外松手也能收到 release）

    // ---- 外部文件拖入的状态与让位动画（绘制只读这些成员，不在 paintEvent 里算布局） ----
    /// 外部拖放处理器：安装在本窗口上的事件过滤器，拖入状态 / 位置 / 路径都从它来
    UrlDropHandler* m_dropHandler{nullptr};
    /// 拖放落点（容器 / 插入位 / 指示器 / 多留的格）与让位动画（见 DockDropController.hpp）
    DockDropController m_drop;

    /// 帧节奏：合并重绘请求、下发帧间隔、按慢帧自动降档（见 DockFramePacer.hpp）
    DockFramePacer m_frames;
    QTimer m_tipTimer;  ///< 图标名提示框的延迟显示定时器（单次）
    /// 预览条的存续轮询：鼠标从图标移到预览条上时 dock 会收到 leaveEvent，
    /// 靠它判断「是否还停在 dock 或预览条范围内」，避免刚移过去预览就消失
    QTimer m_previewTimer;
    /// 悬停状态与预览条：预览锚点由它持有，悬停下标经回调读写本类的 m_hoverIndex，
    /// 提示 / 轮询两个定时器由它启停（判定见 DockHoverPreview.hpp）。
    DockHoverPreview m_hoverPreview;
    QTimer m_revealTimer;        ///< 贴边轮询：隐藏态唤出 + 贴边唤出的 dock 离开保持区后收起
    QTimer m_settingsSaveTimer;  ///< 设置改动的防抖落盘定时器（单次）
    QPropertyAnimation m_slide;  ///< 显示 / 隐藏的位移动画
    QRect m_visibleRect;         ///< 完全显示时的窗口矩形
    /// 摆放区域：可用区域按任务栏常态厚度让位后的矩形（决定 dock 能放到哪）
    QRect m_screenArea;
    /// 唤出条带所在的屏幕物理边界：与任务栏是否自动隐藏无关
    QRect m_revealArea;
    /// 自动隐藏状态机：隐藏态、免打扰、菜单打开、条目按下都在它里面
    DockVisibilityController m_visibility;
    /// 帧计时探针：采样缓冲与批量日志输出都收在它内部
    FrameTimingProbe m_frameProbe;

    /// 全局快捷键注册器：构造时安装原生事件过滤器，首次显示后才注册具体组合
    QScopedPointer<win::GlobalHotkey> m_hotkeys;

    /// 外观转发记账：最近一次推给小部件宿主的皮肤与覆盖值（随后者一起析构）
    DockAppearanceSync m_appearance;
    /// 系统动作处理器：菜单与快捷键触发后的命令都在它里面；依赖与回调在构造时注入
    DockSystemActions m_systemActions;
    /// 条目绘制协作对象：背景、图标、悬停高亮、运行点与拖入落点提示都在它里面。
    /// 依赖（模型、版面、皮肤、图标缓存、拖放落点）在构造时注入，那些成员都声明在它之前
    DockItemPainter m_itemPainter;
    /// 复用的每帧绘制快照：`paintEvent()` 每帧重填全部字段，运行态数组借此保住容量，
    /// 不至于每帧为它分配一次堆内存
    DockItemPainter::FrameState m_frameState;
    /// 小部件宿主缓存与监督者；**必须声明在成员列表最后**：成员按逆序析构，
    /// 它的析构会结束宿主进程并可能再发状态变化，此时上面所有成员（皮肤、模型、探针）
    /// 必须仍然有效，否则会崩在 Release 的析构路径上
    DockWidgetHost m_widgetHost;


    /// 步长越小越平滑、缓存条目越多（缓存上限 32 条）；16px 时 3 个图标的全部增长
};

}  // namespace my_dock::ui
