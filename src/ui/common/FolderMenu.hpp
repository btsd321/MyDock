/**
 * @file   FolderMenu.hpp
 * @brief  文件夹子 dock：点击 Folder 条目时在主 dock 旁弹出一排图标（可滚动）。
 *
 * @details
 * 菜单的交互语义：
 *   - 子列表来自 DockItem::children，由用户在 dock.json 中手动整理（非磁盘枚举）。
 *   - 子项支持 App / Url / Folder（文件夹快捷方式，点击打开，不递归展开）/ Separator。
 *   - 子列表不允许嵌套 MENU（MENU 只在主 dock 层存在）。
 *   - 只显示图标（名称走悬停 tooltip），一次最多显示 `setMaxVisibleItems()` 个，
 *     超出部分用滚轮滚动。
 *   - 弹出方向由 dock 所在边推导：底部 / 顶部 dock → 竖排图标列，
 *     左侧 / 右侧 dock → 横排图标行。
 *   - 鼠标离开「菜单 + 锚点图标 + 两者之间的通道」约 350ms 后自动关闭
 *     （类似资源管理器的预览窗口）；拖入文件期间不自动关闭。
 *   - 不再有「返回上级」条目：点击菜单外、按 Esc 或激活子项即关闭。
 *
 * @note
 * - 只在 GUI 线程使用。
 * - `openAt()` 传入空子列表时不显示。
 * - 析构或 `dismiss()` 时隐藏窗口、停止自动关闭轮询并移除事件过滤器。
 * - `closeRequested` 信号由持有者响应，负责 dismiss + deleteLater + 置空指针。
 * - 菜单本身也接受外部文件拖入（`UrlDropHandler`）：拖入期间在列表末尾画一条插入线，
 *   松手只把路径通过 `childPathsDropped` 交给持有者。**本类不写 DockModel**：dock 是唯一
 *   写配置的地方，它追加完成后再调 `refresh()` 把新子列表推回来。
 */
#pragma once

#include <QElapsedTimer>
#include <QIcon>
#include <QList>
#include <QPoint>
#include <QRect>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <QtGlobal>

#include "core/DockItem.hpp"
#include "render/Skin.hpp"

namespace my_dock::win
{
class IconLoader;
}

namespace my_dock::ui
{
class UrlDropHandler;
/**
 * @brief 文件夹子 dock，显示 dock.json 中用户整理的子列表。
 */
class FolderMenu : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief 构造子菜单。
     * @param iconLoader 与主 dock 共享的图标缓存。
     * @param parent 父窗口；nullptr 表示顶层窗口。
     */
    explicit FolderMenu(win::IconLoader& iconLoader, QWidget* parent = nullptr);

    ~FolderMenu() override;

    Q_DISABLE_COPY(FolderMenu)

    /**
     * @brief 展开子列表并在锚点旁显示。
     * @param children  来自 DockItem::children 的子条目列表（不包含任何占位条目）。
     * @param anchorRect 触发此菜单的图标矩形（屏幕坐标）。
     * @param anchorEdge 触发图标所在 dock 的边（Qt::BottomEdge 等），决定弹出方向与排列方向。
     * @note 空列表直接返回（不显示空面板）。
     */
    void openAt(const QList<core::DockChildItem>& children, const QRect& anchorRect,
                Qt::Edge anchorEdge = Qt::BottomEdge);

    /**
     * @brief 设置一次最多显示的图标数。
     * @param count 可见图标数，夹到 [kMinVisibleItems, kMaxVisibleItems]。
     * @note 菜单已打开时立即重排；滚动位置会被夹回合法区间。设置来自 DockSettings。
     */
    void setMaxVisibleItems(qint32 count);

    /**
     * @brief 隐藏窗口，停止自动关闭轮询并移除全局事件过滤器。
     * @note 命名为 dismiss 以避免遮蔽 QWidget::close()。
     */
    void dismiss();

    /**
     * @brief 用新的子列表刷新已打开的内容（子项增加后由持有者调用）。
     * @param children 来自 DockItem::children 的最新子条目列表。
     * @note 未打开（没有记录锚点 / 不可见）时直接返回：此时没有可刷新的内容，也不能凭空
     *       显示菜单。刷新后条目为空时直接关闭，避免留下空白面板。
     */
    void refresh(const QList<core::DockChildItem>& children);

    /**
     * @brief 应用皮肤配色（文件夹菜单只用到面板相关的颜色）。
     * @param skin 当前生效的皮肤；由 DockWindow 在创建后与换肤时传入。
     * @note 未调用时构造函数已填入 SkinLoader::defaultSpec() 的配色，保证默认构造也能正常绘制。
     */
    void setSkin(const render::SkinSpec& skin);

signals:
    /**
     * @brief 请求关闭本级菜单（点击外部区域 / 离开超时 / 条目激活后）。
     * @details 持有者收到后负责 dismiss() + deleteLater + 置空指针。
     */
    void closeRequested();

    /**
     * @brief 有本地路径被拖到菜单上并释放。
     * @param paths 去重后的本地路径，保持拖拽里的顺序。
     * @note 持有者负责把它们追加成该 Folder 的子项并落盘，然后调 `refresh()`；
     *       本类不直接写模型，避免两处都能改配置。
     * @warning 本信号是**排队发射**的（拖放事件回调里同步发会与 handler 析构撞车），
     *          但持有者仍不得在槽里同步 `delete` 本对象：它可能仍在事件过滤器的调用栈上。
     *          需要关闭时用 `dismiss()` + `deleteLater()`。
     */
    void childPathsDropped(const QStringList& paths);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    /**
     * @brief 一条可显示的菜单条目。
     */
    struct Entry
    {
        QString name;             ///< 显示名称（只用于 tooltip）
        QString target;           ///< 启动目标
        QIcon icon;               ///< 预取图标（loadEntries 阶段填充）
        bool isSeparator{false};  ///< true 时只绘制分隔线，不响应点击
    };

    /**
     * @brief 从子列表构建 m_entries（含图标预取）。
     */
    void loadEntries(const QList<core::DockChildItem>& children);

    /**
     * @brief 计算窗口尺寸并按弹出方向定位，限制到屏幕可用区域。
     */
    void doLayout(const QRect& anchorRect, Qt::Edge anchorEdge);

    /**
     * @brief 绘制单个可见条目（高亮、图标或分隔线）。
     * @param index 绝对下标（从 0 数，不受滚动影响）。
     */
    void drawEntry(QPainter& painter, qsizetype index) const;

    /**
     * @brief 绘制外部拖入时的「末尾插入」提示：沿列表末尾的一条虚线。
     */
    void drawDropLine(QPainter& painter) const;

    /**
     * @brief 绘制滚动条指示（条目超过可见数时显示）。
     */
    void drawScrollBar(QPainter& painter) const;

    /**
     * @brief 返回 index 条目的本地矩形；不在可见范围内时返回空矩形。
     * @param index 绝对下标。
     */
    QRect entryRect(qsizetype index) const;

    /**
     * @brief 命中测试：pos 落在哪个可见条目上，返回**绝对下标**；无则返回 -1。
     */
    qsizetype indexAt(const QPoint& pos) const;

    /**
     * @brief 激活 index 条目：启动文件/URL，或打开目录，然后关闭菜单。
     */
    void activate(qsizetype index);

    /// 当前排列是否横向（左右 dock）；否则竖排（上下 dock）。
    bool isHorizontal() const;

    /// 当前可见条目数（条目总数与 maxVisibleItems 的较小值）。
    qsizetype visibleCount() const;

    /// 条目在主轴上的长度：分隔线更薄。
    qint32 cellExtent(const Entry& entry) const;

    /// 滚动 delta 个条目（正数向后），夹到合法区间并重绘。
    void scrollBy(qint32 delta);

    /// 自动关闭轮询：光标连续离开保活区域达到延迟后发 closeRequested。
    void pollPointer();

    /// 光标是否仍在「菜单 + 锚点图标 + 中间通道」内。
    bool pointerInsideKeepAlive(const QPoint& globalPosition) const;

    win::IconLoader& m_iconLoader;
    QList<Entry> m_entries;
    qsizetype m_hoverIndex{-1};
    /// 当前皮肤（只用面板配色）；默认取内置 Default，避免默认构造的颜色无效导致什么都不画
    render::SkinSpec m_skin;
    /// 外部文件拖入处理器：接受本地文件、拖入状态与松手路径都从它来
    UrlDropHandler* m_dropHandler{nullptr};
    bool m_dropActive{false};  ///< 是否有可接受的拖拽压在菜单上（绘制末尾插入线）
    /// 最近一次 openAt() 的锚点：refresh() 用它重新定位，保证追加子项后菜单不跳位
    QRect m_anchorRect;
    Qt::Edge m_anchorEdge{Qt::BottomEdge};
    /// 一次最多显示的图标数（来自 DockSettings，1–20）
    qint32 m_maxVisibleItems{5};
    /// 第一个可见条目的绝对下标（滚动位置）
    qsizetype m_firstVisible{0};
    /// 本次布局实际能显示的条目数（还会被屏幕可用空间限制）；0 表示尚未计算
    qsizetype m_visibleCountCache{0};
    /// 离开保活区域后的自动关闭轮询
    QTimer m_autoCloseTimer;
    QElapsedTimer m_outsideClock;
    bool m_outsideTracking{false};
    /// 测试注入的光标位置（真实运行时用 QCursor::pos()）
    QPoint m_pointerForTesting;
    bool m_hasPointerForTesting{false};
    qint32 m_autoCloseDelayMs{kAutoCloseDelayMs};

    static constexpr qint32 kCellSize = 44;           ///< 单个图标格子的边长
    static constexpr qint32 kIconSize = 32;           ///< 图标边长
    static constexpr qint32 kSeparatorExtent = 9;     ///< 分隔线在主轴上的厚度
    static constexpr qint32 kPadding = 6;             ///< 面板内边距
    static constexpr qint32 kCornerRadius = 10;       ///< 背景圆角
    static constexpr qint32 kGap = 6;                 ///< 菜单与锚点之间的间距
    static constexpr qint32 kScrollBarWidth = 3;      ///< 滚动条粗细
    static constexpr qint32 kMaxItems = 50;           ///< 单层最多显示条目数
    static constexpr qint32 kPollIntervalMs = 50;     ///< 自动关闭轮询间隔
    static constexpr qint32 kAutoCloseDelayMs = 350;  ///< 离开保活区域后的关闭延迟

public:
#ifdef MYDOCK_TESTING
    /**
     * @brief 测试用：注入光标位置并立即执行一次自动关闭判定。
     * @param globalPosition 屏幕坐标。
     */
    void setPointerForTesting(const QPoint& globalPosition);

    /// 测试用：设置自动关闭延迟（毫秒），0 表示下一次轮询立即关闭。
    void setAutoCloseDelayForTesting(qint32 delayMs);

    /// 测试用：当前第一个可见条目下标。
    qsizetype firstVisibleForTesting() const;

    /// 测试用：当前可见条目数。
    qsizetype visibleCountForTesting() const;

    /// 测试用：当前生效的「一次最多显示」设置值（已夹到 1–20）。
    qint32 maxVisibleItemsForTesting() const;

    /// 测试用：指定绝对下标的条目矩形（不可见时为空）。
    QRect entryRectForTesting(qsizetype index) const;
#endif
};
}  // namespace my_dock::ui
