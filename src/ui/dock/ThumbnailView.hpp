/**
 * @file   ThumbnailView.hpp
 * @brief  基于 DwmRegisterThumbnail 的窗口预览条。
 *
 * @details
 * 以透明顶层窗口的形式浮在 DockWindow 外侧，悬停在运行中的 App 条目时弹出，
 * 展示该进程下的所有可切换窗口缩略图（最多 kMaxThumbnails 个），横向排列。
 * 摆放位置按 dock 停靠边避让（底边上、顶边下、左边右、右边左），并夹取到屏幕可用区：
 * 预览条会接收鼠标，压在 dock 上会挡住相邻图标，顶边停靠时放上方还会跑到屏幕外。
 * 预览条自身接收鼠标：左键点中某个缩略图槽时发出 slotActivated()，
 * 由 DockWindow 负责把对应窗口提到前台并收起预览。
 *
 * 悬停放大与 dock 图标共用同一套内核：
 *   - 曲线与挤压布局来自 `dock::computeMagnifyLayout`（高斯衰减 + erf 两端增长分配，
 *     贴 dock 那一侧的 slack 传 0，增长全部导向屏幕内侧）；
 *   - 光标位置与放大强度由 `ui::MagnifyAnimator` 用弹簧平滑，逐帧驱动重排；
 *   - 每帧重算槽矩形与整条窗口的尺寸 / 位置，**悬停槽不钉在静止屏幕位置**：
 *     放大项自己变宽、左右槽被挤开、整条预览条向两侧 / 远离 dock 的方向增长；
 *     只保证「贴 dock 的那条边不动」与「光标仍落在悬停槽里」，不做平移补偿。
 *
 * DWM 缩略图是操作系统合成层的直接拷贝，不是屏幕截图：
 *   - 只需要 HWND，不需要对目标进程有任何权限；
 *   - 目标最小化或在其他桌面时能继续显示；
 *   - 受 DWM 节流，更新频率由系统决定（约 60fps）。
 *
 * @note
 * - 只在 GUI 线程使用。
 * - 析构时自动注销全部缩略图关系。
 * - `show(handles, anchorRect)` 传入空列表相当于调用 `hide()`。
 * - 窗口**不再**带 Qt::WindowTransparentForInput：点击缩略图必须能命中本窗口，
 *   因此改由 Qt::WindowDoesNotAcceptFocus + WA_ShowWithoutActivating 保证点击时
 *   既不抢 dock 所在应用的前台焦点，也不把预览条自己激活。
 * - 槽矩形（m_slotRects）是绘制、DWM 目标矩形与点击命中的唯一来源，
 *   三者必须始终用同一个函数，否则「看到的位置」和「点到的位置」会错开。
 * - 动画只改槽尺寸与窗口几何，**不重建窗口、不重新注册缩略图**：
 *   DwmRegisterThumbnail 的开销和闪烁都在重注册上，重算目标矩形才是每帧要做的。
 */
#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QRect>
#include <QSize>
#include <QString>
#include <QTimer>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "render/Skin.hpp"
#include "ui/common/MagnifyAnimator.hpp"

namespace my_dock::ui
{
/**
 * @brief 单个缩略图槽的元数据。
 */
struct ThumbnailSlot
{
    quintptr handle{0};  ///< 目标窗口句柄（HWND）
    quintptr rel{0};     ///< DwmRegisterThumbnail 返回的关系句柄；无头平台为 0
    QString title;       ///< 窗口标题（鼠标悬停时显示）
};

/**
 * @brief 窗口预览条。
 */
class ThumbnailView : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief 以 `parent` 为锚点构造预览条。
     * @param parent 父窗口（DockWindow），预览条浮在它上方。
     */
    explicit ThumbnailView(QWidget* parent = nullptr);

    /**
     * @brief 析构时注销所有缩略图关系。
     */
    ~ThumbnailView() override;

    Q_DISABLE_COPY(ThumbnailView)

    /**
     * @brief 显示指定窗口列表的缩略图。
     * @param handles   目标窗口句柄与标题列表；为空则隐藏。
     * @param anchorRect 触发预览的图标矩形，屏幕坐标（调用方先 mapToGlobal）。
     * @param dockEdge  dock 停靠边：预览条放在图标朝屏幕内侧的那一侧
     *                  （底边上 / 顶边下 / 左边右 / 右边左），并夹取到屏幕可用区。
     * @note 每次显示都会重置悬停槽、手型光标与放大动画，从静止布局（倍率 1.0）开始。
     * @note 位置与尺寸的静止基线在 dock::previewPanelRect 里（纯函数，可单测）；
     *       预览条会接收鼠标，压在 dock 上会挡住相邻图标，因此必须按边避让。
     */
    void show(const QList<QPair<quintptr, QString>>& handles, const QRect& anchorRect,
              Qt::Edge dockEdge);

    /**
     * @brief 立即隐藏并注销所有缩略图关系。
     * @note 同时把放大强度归零、停掉动画器并清掉悬停槽与槽矩形：下次显示时状态是干净的。
     */
    void hide();

    /**
     * @brief 应用皮肤配色（预览条只用到面板相关的颜色）。
     * @param skin 当前生效的皮肤；由 DockWindow 在创建后与换肤时传入。
     * @note 未调用时构造函数已填入 SkinLoader::defaultSpec() 的配色，保证默认构造也能正常绘制。
     */
    void setSkin(const render::SkinSpec& skin);

#ifdef MYDOCK_TESTING
    /**
     * @brief 测试观察：当前帧每个槽的矩形（本窗口客户区坐标）。
     * @return 槽矩形列表；未显示时为空。
     */
    QList<QRect> slotRectsForTesting() const;

    /**
     * @brief 测试观察：当前光标命中的槽下标。
     * @return 槽下标，-1 表示不在任何槽上。
     */
    qsizetype hoverSlotForTesting() const;

    /**
     * @brief 测试观察：覆盖「预览条所在屏幕可用区」。
     * @param area 可用区（屏幕坐标）；传空矩形恢复按锚点查真实屏幕。
     * @note 无头平台（minimal）的虚拟屏幕只有 240×320，比预览条还窄，位置会被夹成
     *       固定值，无法断言「贴 dock 的边不动、朝屏幕内长」。用例用它在无头环境里
     *       给一块 1920×1080 的可预测区域；生产目标不定义 MYDOCK_TESTING，看不到这个接口。
     */
    void setScreenAreaForTesting(const QRect& area);

    /**
     * @brief 测试观察：放大动画器本体。
     * @return 动画器指针，可读 cursor() / amount()，也可用 setActive(false) +
     *         advanceForTesting() 做确定性推进。
     * @note 无头用例靠它把弹簧手动推到收敛，避免依赖真实定时器节拍造成断言抖动。
     */
    MagnifyAnimator* animatorForTesting();

    /**
     * @brief 测试观察：已提交（几何 + DWM 目标矩形）的帧数。
     * @return 自本次 show() 起的提交次数。
     * @note 弹簧是按 5ms 一拍推进的，提交却按 DWM 合成节拍节流，两者次数不该相等。
     */
    qsizetype commitCountForTesting() const;

    /**
     * @brief 测试控制：覆盖提交节流间隔。
     * @param intervalMs 毫秒；0 表示每个变化帧都立即提交（逐像素断言用）。
     */
    void setCommitIntervalForTesting(qint32 intervalMs);
#endif

signals:
    /**
     * @brief 用户左键点中了某个缩略图槽。
     * @param handle 被点中槽的目标窗口句柄（HWND 的 quintptr 形式）。
     * @note 预览条不自行隐藏：收起时机由 DockWindow 决定（激活失败也要收）。
     */
    void slotActivated(quintptr handle);

protected:
    /**
     * @brief 重绘背景与槽边框；DWM 缩略图由系统合成，不在 paintEvent 里画。
     * @note 每帧都按当前帧的槽矩形画边框，动画时边框跟着槽一起长大 / 回落。
     */
    void paintEvent(QPaintEvent* event) override;

    /**
     * @brief 跟随光标命中的槽切换手型光标，并把光标位置喂给放大动画器。
     * @param event 鼠标移动事件。
     * @note 每帧都调用：放大峰值跟着弹簧平滑后的光标走（逐帧跟手），而不是只在换槽时重定向。
     */
    void mouseMoveEvent(QMouseEvent* event) override;

    /**
     * @brief 左键释放时按坐标命中槽并发出 slotActivated()。
     * @param event 鼠标按键事件。
     * @note 命中测试读的是**当前帧**的槽矩形，动画进行中点击也能命中正确的槽。
     * @note 点空白处（内边距、槽间距、dock 与预览条之间的间隙）不动作；命中后不自行 hide()。
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

    /**
     * @brief 光标进入预览条：放大强度升到 1，并按当前指针位置先把光标 / 悬停槽摆好。
     * @param event 进入事件。
     * @note 面板可能在静止光标下「长」出来（只收到 Enter、没有 mouseMove）：
     *       这里用事件自带的全局坐标喂一次光标，否则内核拿默认的 0 会把第 0 槽放大。
     */
    void enterEvent(QEnterEvent* event) override;

    /**
     * @brief 光标离开预览条：放大强度回到 0，弹簧把整条预览条收回静止布局。
     * @param event 离开事件。
     * @note 光标只是移到内边距 / 槽间距上时走 mouseMoveEvent，同样保持强度、只挪峰值。
     */
    void leaveEvent(QEvent* event) override;

private:
    /**
     * @brief 主轴两侧还能长多少（逻辑像素）。
     */
    struct MagnifySlack
    {
        qreal leading{0.0};   ///< 起点（左侧）一侧的余量
        qreal trailing{0.0};  ///< 终点（右侧）一侧的余量
    };

    /**
     * @brief 第 index 个缩略图槽的矩形（本窗口客户区坐标，逻辑像素）。
     * @param index 槽下标，从 0 开始。
     * @return 当前帧的槽矩形；绘制、DWM 目标矩形与点击命中共用这一个结果。
     */
    QRect slotRect(qsizetype index) const;

    /**
     * @brief 命中测试：坐标落在哪个缩略图槽上。
     * @param position 本窗口客户区坐标（逻辑像素）。
     * @return 槽下标；落在内边距或槽间距上返回 -1。
     */
    qsizetype slotIndexAt(const QPoint& position) const;

    /**
     * @brief 注销全部缩略图关系并清空槽列表。
     */
    void unregisterAll();

    /**
     * @brief 更新每个缩略图关系的目标矩形（DWM 坐标系为窗口客户区物理像素）。
     * @note 目标矩形取自当前帧的槽矩形，动画每帧调用一次；不重建缩略图关系。
     */
    void updateDestinations();

    /**
     * @brief 单个槽未放大时的基准尺寸（逻辑像素）。
     */
    QSize baseSlotSize() const;

    /**
     * @brief 全部槽都未放大时整条预览条的窗口尺寸（逻辑像素）。
     * @return 尺寸；没有槽时返回空尺寸。
     */
    QSize basePanelSize() const;

    /**
     * @brief 计算锚点所在屏幕的可用区。
     * @param anchorRect 触发图标矩形（屏幕坐标）。
     * @return 可用区；拿不到屏幕信息时返回空矩形（表示不夹取）。
     */
    QRect screenAreaFor(const QRect& anchorRect) const;

    /**
     * @brief 静止布局里整排槽的主轴总长度（首槽左缘到末槽右缘）。
     * @return 逻辑像素；没有槽时为 0。
     * @note 用作动画器光标目标的夹取上界，光标扫到内边距 / 窗口外时不会把峰值送出去。
     */
    qreal magnifyRowEnd() const;

    /**
     * @brief 把屏幕光标换算成内核静止坐标系里的主轴位置。
     * @param globalPosition 光标屏幕坐标（QMouseEvent::globalPosition()）。
     * @return 静止坐标系位置：首槽左缘为 0，末槽右缘为 magnifyRowEnd()。
     * @note 窗口在主轴上按 leadingGrowth 平移，直接用「屏幕坐标 − 静止窗口原点 − 内边距」
     *       换算，避免让光标位置逐帧依赖上一帧的平移量（那会形成自激反馈）。
     */
    qreal magnifyCursorFor(const QPointF& globalPosition) const;

    /**
     * @brief 喂给内核的光标位置：弹簧值夹进内核的静止坐标系。
     * @return 夹到 [0, magnifyRowEnd()] 的光标位置。
     * @note 夹的是**弹簧值**而不是只夹目标：阻尼比 0.9 的弹簧会过冲，目标为 0 时
     *       值会短暂为负，而内核把 cursor < 0 当「没有光标」直接返回全 1 / 零增长，
     *       于是那几帧整条预览条缩回静止布局、下一帧又弹出来，视觉上是闪跳。
     */
    qreal clampedMagnifyCursor() const;

    /**
     * @brief 按屏幕可用区算出主轴两侧的 slack。
     * @return 两侧余量；贴 dock 的一侧恒为 0（朝那侧长会盖住 dock 图标）。
     */
    MagnifySlack magnifySlack() const;

    /**
     * @brief 光标命中槽变化时切换手型光标与悬停槽。
     * @param position 本窗口客户区坐标（逻辑像素）。
     */
    void updateHoverSlot(const QPoint& position);

    /**
     * @brief 按动画器当前值重算一帧：槽矩形、窗口几何、DWM 目标矩形，并重绘。
     * @note 动画器每次推进后都会调用；show() 也调用一次把静止布局摆好。
     * @note 几何与 DWM 只按 DWM 的合成节拍提交（约 60fps），见 commitDue()。
     */
    void applyFrame();

    /**
     * @brief 距上次提交是否已经够久（按 DWM 合成节拍节流）。
     * @return 现在可以提交几何与 DWM 目标矩形返回 true。
     */
    bool commitDue() const;

    /**
     * @brief 安排一次延后提交。
     * @note 节流窗口内被丢掉的那一帧不能真的丢：弹簧收敛后不再有 updated()，
     *       只能靠这个一次性定时器在节拍点把最后一帧补上，否则窗口会停在半路上。
     */
    void scheduleCommit();

    QList<ThumbnailSlot> m_slots;                  ///< 当前注册的缩略图槽
    qsizetype m_hoverSlot{-1};                     ///< 当前光标命中的槽下标，-1 表示不在任何槽上
    QList<QRect> m_slotRects;                      ///< 当前帧每个槽的矩形（绘制 / DWM / 命中共用）
    QRect m_anchorRect;                            ///< 触发图标矩形（屏幕坐标），动画帧重算位置要用
    QRect m_basePanel;                             ///< 静止布局的窗口矩形（屏幕坐标），几何基线
    Qt::Edge m_dockEdge{Qt::BottomEdge};           ///< dock 停靠边，决定预览条放在哪一侧
    QRect m_screenArea;                            ///< 锚点所在屏的可用区；空表示不夹取
    MagnifyAnimator m_animator;                    ///< 放大动画器：弹簧平滑光标位置与放大强度
    QTimer m_commitTimer;                          ///< 提交节流的一次性补帧定时器
    QElapsedTimer m_commitClock;                   ///< 距上次提交几何 / DWM 的时间
    qint32 m_commitIntervalMs{kCommitIntervalMs};  ///< 提交间隔（毫秒）；测试可覆盖为 0 逐帧提交
    qsizetype m_commitCount{0};                    ///< 已提交帧数（测试观察节流是否生效）
    /// 测试用屏幕可用区覆盖；只有定义了 MYDOCK_TESTING 的构建会读它（见 setScreenAreaForTesting）
    QRect m_screenAreaForTesting;
    /// 当前皮肤（只用面板配色）；默认取内置 Default，避免默认构造的颜色无效导致什么都不画
    render::SkinSpec m_skin;

    /// 每个缩略图槽未放大时的宽度（逻辑像素）。同时是内核的条目长度与基准尺寸。
    static constexpr qint32 kSlotWidth = 200;
    /// 每个缩略图槽未放大时的高度（逻辑像素）。
    static constexpr qint32 kSlotHeight = 120;
    /// 槽之间的水平间距（逻辑像素）。
    static constexpr qint32 kSlotSpacing = 8;
    /// 预览条内边距（逻辑像素）。
    static constexpr qint32 kPadding = 8;
    /// 单次展示的最大缩略图数。
    static constexpr qint32 kMaxThumbnails = 5;
    /// 几何 + DWM 的提交间隔（毫秒）。DWM 的合成节拍约 60fps，而弹簧是 5ms 一拍：
    /// 按弹簧节拍逐个 SetWindowPos + 逐槽 DwmUpdateThumbnailProperties 只会灌满合成器队列。
    static constexpr qint32 kCommitIntervalMs = 16;
};
}  // namespace my_dock::ui
