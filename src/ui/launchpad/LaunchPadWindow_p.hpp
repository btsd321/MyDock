/**
 * @file   LaunchPadWindow_p.hpp
 * @brief  `LaunchPadWindow` 的实现细节：成员状态与需要依赖注入的协作对象。
 *
 * @details
 * 只允许 `LaunchPadWindow` 自己的实现文件（`LaunchPadWindow*.cpp`）与测试支撑头
 * `tests/support/ui/launchpad/LaunchPadWindowTestApi.hpp` 包含，不是公开接口的一部分。
 * 测试支撑头要观察成员状态，它是唯一的例外。
 *
 * 公开头 `LaunchPadWindow.hpp` 只留窗口语义、公开入口、嵌套类型、常量与一个指向本结构的
 * 指针。这样新增协作对象或调整成员类型不必改公开面，包含公开头的翻译单元也不必重新解析
 * 数据源、壁纸演示器与 Win32 那些依赖。
 *
 * @note 成员声明顺序即构造与析构顺序，其中几处是刻意的：
 * - `m_iconCache` 在 `m_iconLoader` 之后（构造时用后者初始化）；
 * - `m_contentOverlay` 与 `m_backdropPresenter` 的生命周期牵连控件树与合成器，改动顺序前
 *   先确认 showEvent / hideEvent 里的接线。
 */
#pragma once

#include "ui/launchpad/LaunchPadWindow.hpp"

// 成员用到的完整类型：内部头自己把它们引进来，不依赖公开头的传递包含
#include <QElapsedTimer>
#include <QImage>
#include <QPixmap>
#include <QTimer>

#include "render/SkinLoader.hpp"
#include "ui/common/IconWarmCache.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "ui/launchpad/BackdropCompositor.hpp"
#include "ui/launchpad/BackdropPresenter.hpp"
#include "ui/launchpad/LaunchPadBackdrop.hpp"
#include "ui/launchpad/LaunchPadContentOverlay.hpp"
#include "wallpaper/common/source/BackdropResolver.hpp"
#include "win/shell/IconLoader.hpp"

namespace my_dock::ui
{

/**
 * @brief 窗口的成员状态：数据源、布局缓存、动画时钟、协作对象与测试观察点。
 */
class LaunchPadWindow::Private
{
public:
    /**
     * @brief 构造：只初始化需要依赖的成员，其余按默认值构造。
     */
    Private();

    launcher::LaunchPadSource* m_source{nullptr};  ///< 数据源；不拥有所有权
#if defined(MYDOCK_TESTING)
    /// 注入条目的内存数据源（仅测试目标）：setEntries() 用它顶替真实数据源
    std::unique_ptr<launcher::LaunchPadSource> m_testSource;
    /// 最近一次绘制壁纸时叠加的不透明度（仅测试目标读；-1 表示最近一次绘制没有壁纸）
    qint32 m_lastPaintedBackgroundOpacity{-1};
#endif                             // MYDOCK_TESTING
    win::IconLoader m_iconLoader;  ///< shell 图标解析与按尺寸缓存
    /// 图标位图缓存（条目 id × 边长 × 像素比）；值为空位图表示解析失败（负缓存）
    IconWarmCache m_iconCache;
    /// 用户从系统多图标里选定的那一个（按条目 id 索引；仅 iconIndex >= 0 且无自定义图标时使用）
    QHash<QString, QPixmap> m_indexedIcons;
    /// 背景 / 图标刷新去抖定时器：连续请求只解码最后一次
    QTimer m_backgroundRefreshTimer;
    /// 背景取景协作者：静态位图、动态播放器与帧轮询都由它持有
    BackdropPresenter m_backdropPresenter;
    qint32 m_backdropAttachAttempts{0};                  ///< 背景层绑定重试次数
    LaunchPadContentOverlay* m_contentOverlay{nullptr};  ///< 背景之上的内容绘制层
    QList<launcher::LaunchEntry> m_filtered;             ///< 当前过滤结果（数据源返回的副本）
    /// 槽位（网格格子序号）→ 条目下标；条目槽位可以不连续，命中测试按它 O(1) 查表
    QHash<qint32, qsizetype> m_slotToIndex;
    /// 已被占用的槽位，升序；拖入落点计算直接用它，不再逐次扫描条目
    QList<qint32> m_occupiedSlots;
    qint32 m_maxSlot{-1};         ///< 最大已占槽位；内容高度按它算（-1 表示没有条目）
    qsizetype m_warmCursor{0};    ///< 分帧预热游标：下一个待预热的条目下标
    bool m_warmScheduled{false};  ///< 是否已经排入下一批预热，避免重复排队
    qsizetype m_selected{-1};     ///< 选中项在过滤结果中的下标，-1 表示无
    qsizetype m_hoverIndex{-1};   ///< 悬停项在过滤结果中的下标，-1 表示无
    /// 是否处于批量编辑模式：图标右上角画 ✕ / ✎ 角标，角标优先于图标本体命中
    bool m_batchEditing{false};
    /// 数据源的全量索引是否非空：决定空态文案是「右键空白处添加图标」还是「没有匹配的应用」
    /// （绘制路径每帧都要判断，因此在 applyFilter() 里算好缓存，不在 paintEvent 里调 entries()）
    bool m_sourceHasEntries{false};
    /// 绘制范围（窗口坐标）：宽高各占窗口的 areaPercent%，整体居中、内容从顶部开始
    QRect m_gridArea;
    /// 竖向滚动偏移（像素，向下滚为正）：条目超出一屏时用右侧滚动条与滚轮移动视角
    qint32 m_scrollOffset{0};
    qint32 m_wheelRemainder{0};  ///< 滚轮残余角度（不足一档时累积，避免小增量被丢弃）
    qint32 m_contentHeight{0};   ///< 全部条目排版后的总高度
    qint32 m_maxScroll{0};       ///< 最大滚动偏移，0 表示不需要滚动
    qsizetype m_flowColumns{1};  ///< 按放置区域宽度自动算出的每行最大列数
    QRect m_scrollBarRect;       ///< 右侧滚动条轨道矩形（绘制与命中都用它）
    /// 拖动时的虚线网格缓存：只缓存「一个格子」的小位图，每帧按格子贴图（逐帧重画上百个虚线圆角很贵）
    QPixmap m_dragGridCache;
    quint32 m_dragGridCacheKey{0};  ///< 缓存键（列数/格子/原点），变化即失效
    /// 上一次拖动重绘的区域：拖动只重画「被拖图标走过的地方」，不整窗重绘
    QRect m_lastDragDirtyRect;
    qsizetype m_dragFrom{-1};    ///< 拖动排序的起点下标（-1 表示未按下）
    qsizetype m_dragTarget{-1};  ///< 拖动排序的落点下标
    QPoint m_dragPressPos;       ///< 按下位置，用来算拖动位移与阈值
    QPoint m_cursorPos;          ///< 最近一次鼠标位置（拖动时让图标跟随光标）
    bool m_dragActive{false};    ///< 是否已真正进入拖动（超过系统拖动阈值）
    /// 外部文件拖放的判定与状态通知（只接本地文件、Copy 语义由它保证）
    std::unique_ptr<UrlDropHandler> m_dropHandler;
    /// 外部拖动当前的插入下标：-1 表示没有占位（未拖入或已收回）
    qint32 m_dropInsertion{-1};
    /// 让位动画进度：0 = 条目在原位，1 = 插入位之后的条目整体后移一格
    qreal m_dropProgress{0.0};
    /// 让位动画的方向：true 表示正在展开（拖拽压在上面），false 表示正在收回（拖离 / 松手）
    bool m_dropExpanding{false};
    /// 让位动画帧定时器（16ms）：只在动画未到端点时运行
    QTimer m_dropAnimationTimer;
    /// 让位动画的单调时钟：按实际经过时间推进，掉帧不会把动画拖长或走快
    QElapsedTimer m_dropAnimationClock;
    qint64 m_dropLastTickMs{0};  ///< 上一帧的时间戳（毫秒，相对 m_dropAnimationClock）
    SlidePhase m_slidePhase{SlidePhase::Idle};
    QTimer m_slideTimer;            ///< 波浪动画帧定时器（步进由 setRenderFps() 决定）
    QElapsedTimer m_slideClock;     ///< 波浪动画的单调时钟
    qint64 m_slideElapsedMs{0};     ///< 当前动画已推进的毫秒数
    QList<qreal> m_slideStartOpen;  ///< 退场开始时每格的可见度快照
    /// 本次波浪覆盖的首列（绝对列号）与跨度：起播时按实际用到的列拍快照。
    /// 动画期间窗口被 resize / DPI 变化改掉列数时，逐列延迟与总时长仍按同一份快照，
    /// 否则总时长会先到头（退场提前 close、入场提前放行输入）
    qint32 m_slideFirstColumn{0};
    qint32 m_slideColumns{1};
    /// 起播时的行宽（槽位 → 列号的换算基数）。也必须是快照：
    /// 列号随行宽变化，逐帧用实时行宽会让同一格的波浪位置在 resize 后跳变，
    /// 与 m_slideFirstColumn / m_slideColumns 的快照口径不一致
    qint32 m_slideLayoutColumns{1};
    bool m_allowClose{false};  ///< 已放行的关闭：退场播完的第二次 close，或要求立刻收起
    /// 入场等待首帧：窗口还没画出来时不推进动画时钟（退场 / 停表时必须清掉）
    bool m_slidePending{false};
    Qt::Edge m_dockEdge{Qt::BottomEdge};  ///< dock 停靠边，决定滑动方向
#ifdef MYDOCK_TESTING
    bool m_testSlideAnimationEnabled{false};  ///< 测试里显式打开波浪动画
#endif
    /// 按下时是否落在空白处：只有空白按下、空白松开才算「点空白」
    /// （在图标上按下、滑到空白处松手不该把整个启动台关掉）
    bool m_pressOnBlank{false};
    /// 空白单击屏蔽：右键菜单刚收起时系统会把点击转投到本窗口，这段时间内忽略「点空白关闭」。
    /// 用单调时钟（QElapsedTimer），避免改系统时间/NTP 跳变让屏蔽窗口永不失效
    QElapsedTimer m_blankClickGuard;
    qint64 m_blankClickSuppressMs{0};
    QSize m_cellSize;               ///< 单个格子的尺寸
    QPoint m_gridOrigin;            ///< 第一个格子的左上角
    qint32 m_effectiveIconSize{0};  ///< 布局阶段按可用区缩小后的图标边长
    /// 当前皮肤（只用配色）；默认取内置 Default，避免默认构造的无效色导致整屏不绘制
    render::SkinSpec m_skin = render::SkinLoader::defaultSpec();
};

}  // namespace my_dock::ui
