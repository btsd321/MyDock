/**
 * @file   FolderMenu.hpp
 * @brief  文件夹子 dock：点击 Folder 条目时在主 dock 旁弹出一列「名称药丸 + 图标」。
 *
 * @details
 * 菜单的交互语义：
 *   - 子列表来自 DockItem::children，由用户在 dock.json 中手动整理（非磁盘枚举）。
 *   - 子项支持 App / Url / Folder（文件夹快捷方式，点击打开，不递归展开）/ Separator。
 *   - 子列表不允许嵌套 MENU（MENU 只在主 dock 层存在）。
 *   - 每项显示「深色名称药丸 + 图标」：名称常驻（不再用悬停 tooltip），面板本身不画底色，
 *     图标直接浮在桌面上；一次最多显示 `setMaxVisibleItems()` 个，超出部分用滚轮滚动。
 *   - 弹出方向由 dock 所在边推导：底部 / 顶部 dock → 竖排图标列，
 *     左侧 / 右侧 dock → 横排图标行。
 *   - 指针离开「菜单 + 锚点图标 + 整个 dock + 两者之间的通道」约 350ms 后自动关闭
 *     （把 dock 也算进保活区：进入「选择状态」后指针会停到别的 dock 图标上点它，
 *      此时菜单必须留着）；拖入文件期间不自动关闭。
 *   - 不再是「悬停即弹」的临时菜单：打开后由持有者保持在「选择状态」，直到再点一次
 *     列表菜单图标、点其他 dock 图标、按 Esc、点击菜单外或离开保活区才收起。
 *   - 条目右键出「图标设置 / 打开文件位置 / 上移 / 下移 / 删除子条目」，
 *     空白右键出「添加子条目…」；菜单只发信号，写 DockModel 的仍是持有者。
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
}  // namespace my_dock::win

class QContextMenuEvent;
class QMenu;

namespace my_dock::ui
{
struct FolderMenuTestApi;  ///< 用例专用入口（tests/support/ui/common/）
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
     * @param dockRect 主 dock 窗口的屏幕矩形，并入保活区；空表示不并入。
     * @note 空列表直接返回（不显示空面板）。
     */
    void openAt(const QList<core::DockChildItem>& children, const QRect& anchorRect,
                Qt::Edge anchorEdge = Qt::BottomEdge, const QRect& dockRect = QRect());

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
     * @brief 应用皮肤配色（只影响分隔线、滚动条、插入线与右键菜单；名称药丸是固定深色）。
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
     * @brief 菜单的显示状态变了（打开 / 收起）。
     * @param active true 表示刚展开、false 表示已收起。
     * @note 持有者据此进入 / 退出「选择状态」（冻结放大、暂时不自动隐藏），
     *       不要再自己成对记住「我打开过菜单」：收起可能由菜单自身触发（Esc / 点外面 /
     *       离开保活区），也可能由持有者触发（收起列表、隐藏 dock、销毁窗口），
     *       只有一处出口才不会漏恢复。
     */
    void stateChanged(bool active);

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

    /**
     * @brief 请求编辑某条子项（右键「图标设置…」）。
     * @param childId 子条目 id；持有者按 id 现查，避免下标在菜单打开期间漂移。
     */
    void childEditRequested(const QString& childId);

    /**
     * @brief 请求在资源管理器里定位某条子项（右键「打开文件位置」）。
     * @param childId 子条目 id。
     */
    void childRevealRequested(const QString& childId);

    /**
     * @brief 请求调整某条子项在列表里的位置（右键「上移 / 下移」）。
     * @param childId 子条目 id。
     * @param delta -1 上移、+1 下移。
     */
    void childMoveRequested(const QString& childId, qint32 delta);

    /**
     * @brief 请求删除某条子项（右键「删除子条目」）。
     * @param childId 子条目 id。
     */
    void childRemoveRequested(const QString& childId);

    /**
     * @brief 请求添加子项（空白处右键「添加子条目…」）。
     */
    void childAddRequested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    /**
     * @brief 右键：按位置弹出子项动作菜单（条目上）或「添加子条目…」（空白处）。
     * @param event 右键事件；exec() 期间暂停自动关闭，见 setAutoCloseHold()。
     */
    void contextMenuEvent(QContextMenuEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    /**
     * @brief 一条可显示的菜单条目。
     */
    struct Entry
    {
        QString id;               ///< 子条目 id（右键动作按它回查模型）
        QString name;             ///< 显示名称（常驻在药丸里）
        QString target;           ///< 启动目标（判断「打开文件位置」是否可用）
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
     * @brief 绘制单个可见条目（名称药丸、图标或分隔线）。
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
     * @brief 按本地坐标构建右键菜单（条目上 → 子项动作；空白处 → 添加子条目）。
     * @param localPosition 右键位置（窗口坐标）。
     * @return 新建的菜单，所有权交给调用方；`contextMenuEvent` 直接 exec() 它。
     * @note 单独抽出来是为了让用例能检查菜单动作与信号，而不必真的 exec() 一个会阻塞
     *       事件循环的菜单。
     */
    QMenu* createContextMenu(const QPoint& localPosition);

    /**
     * @brief 暂停 / 恢复自动关闭与「点外面即关」。
     * @param hold true 表示暂停（右键菜单弹出、或弹出的编辑器是模态时）。
     * @note 右键菜单是独立窗口、编辑器是模态窗口，指针一旦离开保活区就会被 350ms 轮询
     *       收掉；而此刻 QMenu::exec() 或对话框的嵌套事件循环还在栈上，收掉菜单会把它
     *       连同子 QMenu 一起 deleteLater，造成 use-after-free。
     */
    void setAutoCloseHold(bool hold);

    /**
     * @brief 激活 index 条目：启动文件/URL，或打开目录，然后关闭菜单。
     */
    void activate(qsizetype index);

    /**
     * @brief 名称药丸的矩形（窗口坐标）。
     * @param index 绝对下标。
     * @return 药丸矩形；分隔线或越界为空。
     * @note 右边缘与图标保持固定间距 kPillGap：竖排时各行药丸右对齐、图标排成一列，
     *       名字长短只影响药丸向左伸出的长度。
     */
    QRect pillRect(qsizetype index) const;

    /**
     * @brief 子图标在窗口里的矩形。
     * @param index 绝对下标。
     * @return 图标矩形；分隔线或越界为空。
     * @note 图标贴条目矩形右边缘，因此竖排时整列对齐，并与 dock 上的锚点图标同列
     *       （窗口横向位置由 doLayout() 反推，见那里的说明）。
     */
    QRect iconRect(qsizetype index) const;

    /**
     * @brief 名称药丸的宽度（已按上限截断文本）。
     * @param index 绝对下标。
     * @return 逻辑像素宽度；分隔线返回 0。
     */
    qint32 pillWidth(qsizetype index) const;

    /**
     * @brief 一条目在主轴上的内容长度（名称药丸 + 间距 + 图标）。
     * @param index 绝对下标。
     * @return 逻辑像素长度；分隔线返回 `kSeparatorExtent`。
     */
    qint32 contentExtent(qsizetype index) const;

    /// 当前排列是否横向（左右 dock）；否则竖排（上下 dock）。
    bool isHorizontal() const;

    /// 当前可见条目数（条目总数与 maxVisibleItems 的较小值）。
    qsizetype visibleCount() const;

    /// 条目在主轴上的长度：分隔线更薄；竖排固定行高，横排按内容宽度。
    qint32 cellExtent(qsizetype index) const;

    /// 滚动 delta 个条目（正数向后），夹到合法区间并重绘。
    void scrollBy(qint32 delta);

    /// 自动关闭轮询：光标连续离开保活区域达到延迟后发 closeRequested。
    void pollPointer();

    /// 光标是否仍在「菜单 + 锚点图标 + 主 dock + 中间通道」内。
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
    /// 主 dock 的屏幕矩形：并入保活区，指针停在别的 dock 图标上时菜单不收起
    QRect m_dockRect;
    Qt::Edge m_anchorEdge{Qt::BottomEdge};
    /// 一次最多显示的图标数（来自 DockSettings，1–20）
    qint32 m_maxVisibleItems{5};
    /// 第一个可见条目的绝对下标（滚动位置）
    qsizetype m_firstVisible{0};
    /// 本次布局实际能显示的条目数（还会被屏幕可用空间限制）；0 表示尚未计算
    qsizetype m_visibleCountCache{0};
    /// 本次布局的内容宽度（竖排时是各行共用的内宽，横排时是内容总长）
    qint32 m_innerWidth{0};
    /// 离开保活区域后的自动关闭轮询
    QTimer m_autoCloseTimer;
    QElapsedTimer m_outsideClock;
    bool m_outsideTracking{false};
    /// 暂停自动关闭（右键菜单 exec() 期间、或弹出的编辑器是模态时）
    bool m_autoCloseHold{false};
    /// 测试注入的光标位置（真实运行时用 QCursor::pos()）
    QPoint m_testPointer;
    bool m_testHasPointer{false};
    qint32 m_autoCloseDelayMs{kAutoCloseDelayMs};

    static constexpr qint32 kRowHeight = 40;          ///< 单行高度（图标区 + 上下留白）
    static constexpr qint32 kIconSize = 32;           ///< 图标边长
    static constexpr qint32 kPillHeight = 24;         ///< 名称药丸高度
    static constexpr qint32 kPillRadius = 12;         ///< 名称药丸圆角
    static constexpr qint32 kPillPadH = 10;           ///< 名称药丸左右内边距
    static constexpr qint32 kPillMaxTextWidth = 168;  ///< 名称文字最大宽度（超出省略号）
    static constexpr qint32 kPillGap = 8;          ///< 药丸右边缘与图标左边缘之间的距离（逻辑像素）
    static constexpr qint32 kEntryRadius = 8;      ///< 悬停高亮圆角
    static constexpr qint32 kSeparatorExtent = 9;  ///< 分隔线在主轴上的厚度
    static constexpr qint32 kPadding = 8;          ///< 面板内边距
    static constexpr qint32 kGap = 6;              ///< 菜单与锚点之间的间距
    static constexpr qint32 kScrollBarWidth = 3;   ///< 滚动条粗细
    static constexpr qint32 kMaxItems = 50;        ///< 单层最多显示条目数
    static constexpr qint32 kPollIntervalMs = 50;  ///< 自动关闭轮询间隔
    static constexpr qint32 kAutoCloseDelayMs = 350;  ///< 离开保活区域后的关闭延迟
    /// 输入不透明底的最低 alpha：透明顶层的透明像素会把点击漏给桌面，
    /// 药丸之间的空隙也必须能吃住点击与悬停。1 是能保持命中又能肉眼不可见的最小值
    static constexpr qint32 kInputFloorAlpha = 1;

public:
#ifdef MYDOCK_TESTING
    // 用例专用接口收在 FolderMenuTestApi（tests/support/ui/common/）。
    friend struct FolderMenuTestApi;
#endif
};
}  // namespace my_dock::ui
