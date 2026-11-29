/**
 * @file   DockWindow.hpp
 * @brief  Dock 主窗口声明：图标布局、悬停高亮与点击启动。
 *
 * @details
 * 窗口形态：无边框、透明背景、置顶、不进任务栏、贴住停靠边。
 * 绘制集中在 paintEvent，图标由系统 shell 提供，布局与命中测试交给 DockLayout。
 * 启动台的模型、后台索引与窗口生命周期由 LaunchPadController 负责，
 * 帧计时采样由 FrameTimingProbe 负责，本类只做窗口编排与绘制。
 *
 * 配色、内边距与运行点样式来自 render::SkinManager（当前生效的 SkinSpec），
 * 具体绘制交给 render::SkinPainter：paintEvent 里只贴 SkinPainter 已合成为位图并缓存
 * 的背景，不再有写死的颜色、圆角与尺寸常量；换肤时 applySkin() 重建布局并清缓存，
 * 背景位图在 updateScreenGeometry() / showEvent() 里预热，绘制路径不做图片 IO。
 *
 * 启动台的所有权与线程模型在 LaunchPadController 里（改动那块代码前先读它的文件头）：
 * - 长期模型由控制器独占（`std::unique_ptr`），窗口只通过 `setSource()` 拿到裸指针；
 * - 索引在 worker 线程里跑在一个**临时**模型上，与 GUI 线程零共享，因此不需要锁；
 * - 完成后回到 GUI 线程合并启动计数并替换条目，模型身份全程不变；
 * - worker 线程不触碰 DockWindow、窗口或任何 GUI 状态。
 *
 * 本窗口还负责**小部件宿主**（`my_dock_widgets.exe`）的界面接线与控制面：
 * - `widgets::HostSupervisor` 是宿主生命周期与命令的唯一入口，本类只在菜单 / 快捷键槽里
 *   调用它，绘制与悬停路径一律不碰（它会在 GUI 线程的套接字与定时器上推进状态机）；
 * - 右键「小部件」子菜单：添加 8 种内置小部件、全部显示 / 隐藏、重试 / 移除被隔离实例、
 *   重启宿主，以及「小部件宿主已停止（点击重启）」；
 * - 全局快捷键（7 个动作）的动作实现在本类里，注册交给 `win::GlobalHotkey`；
 *   改键入口是 Dock 设置的「快捷键」页，打开设置窗口期间释放全部热键、关闭后重注册；
 * - 皮肤转发：换肤后把「皮肤 id + 用户覆盖的圆角 / 透明度」转给宿主，宿主按同一口径折算。
 *
 * 窗口预览（`ThumbnailView`）的存活与激活规则：
 * - 悬停在运行中的 App 条目上时弹出独立的顶层预览条，展示该进程的全部窗口缩略图；
 * - 预览条自身接收鼠标（不再穿透），左键点中某个缩略图 → `activatePreviewWindow()`
 *   把对应窗口提到前台并收起预览，激活失败只记日志；
 * - 存续判定不用 dock 自己的 enter / leave：光标穿过图标与预览条之间那几像素间隙时，
 *   由保活带 `previewKeepAliveZone()`（纯几何在 `dock::previewKeepAliveZone`）兜住，
 *   存续轮询只在「既不在 dock 上、也不在保活带或预览条上」时才收起。
 *
 * 悬停放大（与预览条共用 `dock::computeMagnifyLayout` 这套内核）：
 * - **变换 + 背景增长**：图标按倍率缩放、按位移平移，dock 条窗口每帧按
 *   `leadingGrowth + trailingGrowth` 变长（实现见 `DockWindowMagnify.cpp`）；
 * - **弹簧平滑**：`ui::MagnifyAnimator` 平滑光标位置与放大强度，5ms 节拍只在未收敛时跑；
 * - **取消原地放大**：不再在固定槽内缩放，放大项会挤开邻居，静止布局也不再为放大预留；
 * - 命中 / 高亮 / 运行点 / tooltip / 预览锚点全部读**变换后**的矩形（`frameItemRect()`）；
 *   内部拖动与外部拖入期间放大强度强制为 0，命中回到静止布局，让位逻辑不受影响；
 * - 窗口按增长变长后，AppBar 预留与自动隐藏几何仍用静止矩形 `m_visibleRect`，
 *   否则逐帧改工作区会把桌面图标挤来挤去。
 *
 * @note
 * - 窗口标志在构造函数内一次性设定，运行期修改会破坏透明与置顶行为。
 * - 尺寸使用 Qt 6 逻辑像素，由框架按 DPI 自动缩放，不要手工乘 devicePixelRatio。
 * - 宿主与全局热键都推迟到首次 `showEvent` 才启动 / 注册：构造期不占用系统级资源，
 *   也让用例可以构造一个「不拉起宿主」的窗口（见 `MYDOCK_TESTING` 的门控接口）。
 *
 * @warning 透明窗口必须整块重绘背景，否则切换屏幕或缩放后会出现残影。
 */
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QLoggingCategory>
#include <QPoint>
#include <QPointer>
#include <QPropertyAnimation>
#include <QRect>
#include <QScopedPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <QtMath>

#include "core/DockItem.hpp"
#include "core/DockModel.hpp"
#include "dock/DockLayout.hpp"
#include "dock/MagnifyLayout.hpp"
#include "render/SkinManager.hpp"
#include "render/SkinPainter.hpp"
#include "ui/common/FrameTimingProbe.hpp"
#include "ui/common/IconWarmCache.hpp"
#include "ui/common/MagnifyAnimator.hpp"
#include "ui/common/MenuActionIcons.hpp"
#include "ui/dialogs/DockSettingsDialog.hpp"
#include "ui/dock/DockAction.hpp"
#include "ui/dock/DockAppearanceSync.hpp"
#include "ui/dock/DockVisibilityController.hpp"
#include "ui/dock/DockWidgetHost.hpp"
#include "ui/dock/ThumbnailView.hpp"
#include "ui/launchpad/LaunchPadController.hpp"
#include "widgets/host/HostSupervisor.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "win/input/GlobalHotkey.hpp"
#include "win/input/RunningApps.hpp"
#include "win/shell/IconLoader.hpp"
#include "win/shell/RecycleBin.hpp"
#include "win/system/AppBar.hpp"

class QMenu;
class QScreen;
class QPainter;
/// dock 主窗口的日志分类（五个 TU 共用一份声明，定义在 DockWindow.cpp）。
Q_DECLARE_LOGGING_CATEGORY(lcDock)

namespace my_dock::ui
{
class FolderMenu;
class UrlDropHandler;
}  // namespace my_dock::ui

namespace my_dock::ui
{
/**
 * @brief Dock 主窗口。
 *
 * 负责把 DockModel 的条目画出来，并把鼠标交互转成启动动作；
 * 配置读写与几何计算分别由 core::DockModel 与 dock::DockLayout 承担。
 */
class DockWindow : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief 构造 Dock 窗口：加载配置、初始化窗口属性与几何。
     * @param parent 父窗口；默认无父对象，Dock 作为顶层窗口存在。
     */
    explicit DockWindow(QWidget* parent = nullptr);

    /**
     * @brief 析构窗口。
     */
    ~DockWindow() override;

    /**
     * @brief 让注册表里的自启动项与当前设置一致（启动时与打开设置窗口前各调用一次）。
     * @param error 可选错误输出，失败时的中文原因。
     * @return 配置为开且写入成功、或配置为关且删除成功（本来就没有也算）返回 true；
     *         注册表读写失败或配置未加载成功返回 false。
     * @note 主要用途是「程序换过目录」后把注册表里的旧路径改写成当前 exe；配置为关时
     *       顺便清掉遗留值。配置文件读失败时**不做任何改动**：此时模型里是默认设置，
     *       照着删会误伤用户真实打开的自启动项。**不能放进构造函数**：桌面用例构造
     *       DockWindow 时会去改当前用户真实的注册表；用例也不应通过右键菜单 / `Alt+T`
     *       打开设置窗口来间接触发它（`openDockSettings()` 也会对账）。
     */
    bool syncAutoStart(QString* error = nullptr);

public slots:
    /**
     * @brief 响应第二次启动：若处于自动隐藏态则唤出，并重新计算几何。
     * @note 由 main.cpp 在收到副实例消息时调用；dock 不抢焦点，只滑出显示。
     */
    void reveal();

#ifdef MYDOCK_TESTING
    // ---- 用例专用接口：只在定义 MYDOCK_TESTING 的目标里可见 ----
    // 生产目标没有该宏，误用会直接编译失败（与 LaunchPadModel 的测试接口同一约定）。

    /**
     * @brief 关掉「首次显示自动拉起宿主」。
     * @param enable false 表示 showEvent 不再调 `HostSupervisor::start()`。
     * @note 用例必须在 show() **之前**调用：测试机上不一定有 `my_dock_widgets.exe`，
     *       而 `start()` 会真的 `QProcess` 起一个进程。
     */
    void setHostAutoStartForTesting(bool enable);

    /**
     * @brief 立即重新应用一次皮肤（触发皮肤转发记录）。
     */
    void applySkinForTesting();

    /**
     * @brief 注入条目列表（等价于一次配置加载），用于菜单可删性 / 打开条件等用例。
     * @param items 新的条目列表。
     */
    void setItemsForTesting(const QList<core::DockItem>& items);

    /**
     * @brief 当前条目列表（含子项），供拖放用例断言落库结果。
     */
    QList<core::DockItem> itemsForTesting() const;

    /**
     * @brief 第 index 个图标的局部矩形（未叠加让位 / 放大偏移）。
     * @param index 条目下标。
     * @return 图标矩形；越界时返回空矩形。
     * @note 拖放用例靠它把合成事件的落点放在「某个图标中心」或「两个图标之间」。
     */
    QRect iconRectForTesting(qsizetype index) const;

    /**
     * @brief 外部拖拽是否正压在窗口上（UrlDropHandler 的 dragActiveChanged 状态）。
     */
    bool externalDragActiveForTesting() const;

    /**
     * @brief 当前计算出的插入下标（0..条目数）；不在插入模式时返回 -1。
     */
    qsizetype externalDropInsertIndexForTesting() const;

    /**
     * @brief 当前命中的 Folder 下标；不在 Folder 模式时返回 -1。
     */
    qsizetype externalDropFolderIndexForTesting() const;

    /**
     * @brief 当前命中的启动台图标下标；不是启动台落点时返回 -1。
     */
    qsizetype externalDropLaunchPadIndexForTesting() const;

    /**
     * @brief 落点指示器（占位块 / Folder 角标 / 让位偏移）当前是否可见。
     * @note 拖离与松手后指示器立刻关掉，但落点下标会保留到下一轮拖拽（供落库使用），
     *       两者要分开断言。
     */
    bool externalDropIndicatorActiveForTesting() const;

    /**
     * @brief 占位块的展开进度 0..1（让位动画的驱动量）。
     */
    qreal externalDropOpenForTesting() const;

    /**
     * @brief 第 index 个条目当前的让位偏移（逻辑像素）。
     * @param index 条目下标；越界返回 0。
     */
    qreal externalDropOffsetForTesting(qsizetype index) const;

    /**
     * @brief 一个格子沿主轴的步进（图标边长 + 间距），让位动画的目标值。
     */
    qreal dropSlotStrideForTesting() const;

    /**
     * @brief 注入设置并立即应用（等价于在 Dock 设置窗口里改完一项）。
     * @param settings 新的设置；内部会归一化。
     * @note 不落盘：用例只验证「设置 → 布局 / 工作区 / 可见性」的联动。
     */
    void setSettingsForTesting(const core::DockSettings& settings);

    /**
     * @brief 当前是否处于隐藏态。
     */
    bool dockHiddenForTesting() const;

    /**
     * @brief 模拟一次自动隐藏滑出（不设置「用户主动隐藏」标记）。
     */
    void hideDockForTesting();

    /**
     * @brief 唤出 dock（等价于贴边唤出 / 热键显示）。
     */
    void showDockForTesting();

    /**
     * @brief 走一次快捷键的显示/隐藏切换（等价于按 Alt+D）。
     */
    void toggleDockForTesting();

    /**
     * @brief 当前生效的设置副本（用例据此在原有基础上改单项）。
     */
    core::DockSettings settingsForTesting() const;

    /**
     * @brief 用例专用：当前实际生效的绘制帧率（可能已被自动降档）。
     * @return 30 / 60 / 90 / 120 之一。
     */
    qint32 effectiveRenderFpsForTesting() const;

    /**
     * @brief 用例专用：让位动画定时器的步进间隔。
     * @return 1000 / 有效帧率（整数毫秒）。
     */
    qint32 dropAnimIntervalForTesting() const;

    /**
     * @brief 用例专用：喂一帧绘制耗时，驱动自动降档逻辑。
     * @param costMs 本帧耗时（毫秒）。
     * @note 生产路径由 paintEvent() 调用 notePaintCost()；用例里 dock 一般不显示，
     *       因此这里绕过「只在可见时统计」的前置条件直接喂值。
     */
    void notePaintCostForTesting(qint32 costMs);

    /**
     * @brief 构建与 `contextMenuEvent` 相同内容的右键菜单，但不 exec()。
     * @param index 右键命中的条目下标，-1 表示空白处。
     * @return 新建的菜单，父对象是本窗口；调用方负责释放。
     */
    QMenu* createContextMenuForTesting(qsizetype index);

    /// @brief 最近一次转发给宿主的皮肤标识。
    QString lastSkinPushIdForTesting() const
    {
        return m_appearance.lastSkinId();
    }

    /// @brief 最近一次转发给宿主的圆角覆盖值。
    qint32 lastSkinPushCornerRadiusForTesting() const
    {
        return m_appearance.lastSkinCornerRadius();
    }

    /// @brief 最近一次转发给宿主的不透明度覆盖值。
    qint32 lastSkinPushOpacityForTesting() const
    {
        return m_appearance.lastSkinOpacity();
    }

    /// @brief 皮肤转发的累计次数（构造期至少一次）。
    qint32 skinPushCountForTesting() const
    {
        return m_appearance.pushCount();
    }

    /// @brief 缓存实例是否全部可见（Alt+W 取反方向的判定依据）。
    bool allWidgetsVisibleForTesting() const
    {
        return allWidgetsVisible();
    }

    /**
     * @brief 放大动画器（只读）：用例断言 amount 的收敛、初始值与被拖拽压住的行为。
     */
    const MagnifyAnimator& animatorForTesting() const
    {
        return m_magnify;
    }

    /// @brief 本帧逐条目视觉倍率（来自统一放大内核）。
    QList<qreal> frameScalesForTesting() const
    {
        return m_frameLayout.scales;
    }

    /// @brief 本帧逐条目主轴位移（来自统一放大内核）。
    QList<qreal> frameOffsetsForTesting() const
    {
        return m_frameLayout.offsets;
    }

    /// @brief 本帧实际生效的最大倍率（被屏幕余量压过之后的值）。
    qreal frameMaxScaleForTesting() const
    {
        return m_frameLayout.effectiveMaxScale;
    }

    /**
     * @brief 条目在当前帧的视觉矩形（含放大缩放与平移，不含让位 / 拖动位移）。
     * @param index 条目下标；越界返回空矩形。
     */
    QRect frameItemRectForTesting(qsizetype index) const;

    /// @brief 当前按下的条目下标（-1 表示未按下），用于断言命中测试。
    qsizetype pressedIndexForTesting() const
    {
        return m_pressIndex;
    }

    /**
     * @brief 命中测试入口：与鼠标事件 / 右键菜单走同一个函数。
     * @param localPosition 窗口局部坐标。
     * @return 条目下标；落在交叉轴留白或整条之外返回 -1。
     */
    qsizetype hitIndexForTesting(const QPoint& localPosition) const;

    /// @brief 本帧起点侧增长量（逻辑像素，来自放大内核）。
    qreal frameLeadingGrowthForTesting() const;

    /// @brief 本帧终点侧增长量（逻辑像素，来自放大内核）。
    qreal frameTrailingGrowthForTesting() const;

    /**
     * @brief 直接写入光标弹簧状态并重算本帧（模拟弹簧过冲）。
     * @param cursor 条内坐标的光标值，可以故意传负值。
     * @note 会冻结动画定时器：用例据此刻的 m_frameLayout 断言「负值被夹回条范围」，
     *       而不是被下一帧弹簧覆盖。生产构建没有这个接口。
     */
    void forceMagnifyCursorForTesting(qreal cursor);
#endif

protected:
    /**
     * @brief 绘制背景、图标与悬停高亮。
     * @param event 绘制事件，携带需要重绘的区域。
     * @note 绘制路径保持无堆分配；图标来自 IconLoader 的内存缓存。
     */
    void paintEvent(QPaintEvent* event) override;

    /**
     * @brief 处理键盘事件；Esc 关闭窗口，供调试使用。
     * @param event 键盘事件。
     */
    void keyPressEvent(QKeyEvent* event) override;

    /**
     * @brief 记录左键按下的图标，为可能的拖拽排序做准备。
     * @param event 鼠标按下事件。
     */
    void mousePressEvent(QMouseEvent* event) override;

    /**
     * @brief 更新悬停图标并刷新高亮；按住左键拖动时实时重排条目。
     * @param event 鼠标移动事件。
     */
    void mouseMoveEvent(QMouseEvent* event) override;

    /**
     * @brief 左键释放时启动当前图标对应的目标。
     * @param event 鼠标按键事件。
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

    /**
     * @brief 鼠标离开窗口时清除悬停状态；光标仍在保持区（dock 矩形或唤出条带）时不排隐藏。
     * @param event 离开事件。
     * @note 贴边唤出的 dock 由贴边轮询负责收起；热键 / 菜单唤出的仍在这里排延迟隐藏。
     */
    void leaveEvent(QEvent* event) override;

    /**
     * @brief 鼠标进入窗口时取消隐藏定时器并接管放大状态。
     * @param event 进入事件。
     * @note 自动唤出只由贴边轮询负责：滑动动画会让窗口从光标下方扫过、产生合成的
     *       enterEvent，在这里唤出会导致「贴边不动 → 反复上滑」。
     */
    void enterEvent(QEnterEvent* event) override;

    /**
     * @brief 窗口显示后按需注册 AppBar 并预留工作区。
     * @param event 显示事件。
     */
    void showEvent(QShowEvent* event) override;

    /**
     * @brief 关闭前注销 AppBar，恢复系统工作区。
     * @param event 关闭事件。
     */
    void closeEvent(QCloseEvent* event) override;

    /**
     * @brief 弹出右键菜单。
     * @param event 右键菜单事件。
     */
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    /**
     * @brief 设置无边框、透明、置顶、不占任务栏等窗口标志。
     */
    void initWindowFlags();

    /**
     * @brief 收集当前条目里分隔符的下标。
     * @return 分隔符下标集合，供 DockLayout 按窄宽度算几何。
     * @note 条目增删与拖动排序都会改变下标，凡是重建布局或改条目之后都要重新下发。
     */
    QSet<qsizetype> dividerIndexes() const;

    /**
     * @brief 按条目数量与光标所在屏幕计算几何：沿主轴居中并贴住该屏停靠边。
     */
    void updateScreenGeometry();

    /**
     * @brief 应用当前皮肤：重设绘制器、按皮肤 metrics 重建布局、同步子窗口配色并预热背景。
     *
     * @details
     * 调用点在构造函数末尾（首次应用）与 SkinManager::skinChanged 信号（换肤、透明度 /
     * 圆角覆盖变化、用户皮肤热加载）上：
     * 1. `m_skinPainter.setSkin()` 换皮肤并清空背景位图缓存；
     * 2. 用皮肤的内边距与间距重建 dock::DockLayout（图标边长沿用当前值，不随皮肤变）；
     * 3. 预览条与已打开的文件夹子菜单跟随换色 —— 子菜单持有旧配色，直接关闭销毁，
     *    下次点击时用新皮肤重建；
     * 4. 按皮肤 backdrop 开关亚克力，并重算几何、预热背景位图后重绘。
     *
     * @note 亚克力只在窗口 `isVisible()` 时应用：`winId()` 会强制创建原生窗口，
     *       构造期间调用会让窗口在 show() 之前就绑定到错误的屏幕。
     * @note 换肤必然改变内边距，因此这里必须重算几何（`updateScreenGeometry()`），
     *       否则窗口尺寸与图标矩形会与皮肤对不上。
     */
    void applySkin();

    /**
     * @brief 按当前皮肤的 backdrop 开关系统亚克力背景（不支持时静默退回纯色半透明）。
     * @note 只在窗口可见时调用；重复调用是幂等的。
     */
    void applyBackdrop();

    /**
     * @brief 绘制单个图标（含悬停高亮、放大与间隔符）。
     * @param painter 当前绘制上下文。
     * @param index 条目下标。
     * @note 放大倍率与位移来自本帧的 `m_frameLayout`（updateMagnifyFrame() 算好）；
     *       绘制里只做一次 magnifiedItemRect 变换，不重算布局。
     * @note 外部拖入时按 `m_dropOffsets` 沿主轴平移，实现「让位」动画；偏移是预先算好的
     *       成员状态，绘制里不做布局重算。
     */
    void drawItem(QPainter& painter, qsizetype index);

    /**
     * @brief 绘制外部拖入的插入位：虚线圆角占位块。
     * @param painter 当前绘制上下文。
     * @note 只在「插入新图标」模式下有落点时绘制；展开程度取 `m_dropOpen`，
     *       颜色取皮肤的选中 / 悬停色并按 opacity 与展开进度折算。
     */
    void drawDropPlaceholder(QPainter& painter);

    /**
     * @brief 绘制容器落点的提示：高亮环 + 右上角「＋」角标。
     * @param painter 当前绘制上下文。
     * @note 拖到 Folder 图标上是「作为子项加入」、拖到启动台图标上是「加进启动台」，
     *       两者都不展开空槽，因此只用同一套高亮与角标表达；有效目标见 dropBadgeIndex()。
     */
    void drawDropTargetBadge(QPainter& painter);

    /**
     * @brief 启动条目对应的目标。
     * @param item 待启动的条目。
     * @note 本地路径走 QUrl::fromLocalFile，URI 类目标按原样交给 shell。
     */
    void launchItem(const core::DockItem& item, qsizetype index);

    /**
     * @brief 打开 Folder 条目：有子条目时弹出子 dock，空菜单退回打开 target。
     * @param item Folder 条目。
     * @param index 条目在主列表中的下标，用于定位弹出锚点。
     */
    void openFolderEntry(const core::DockItem& item, qsizetype index);

    /**
     * @brief 把条目的 target 交给 shell 打开（本地路径或 URI）。
     * @param item 待打开的条目。
     * @note 该函数不判断类型能力，调用方负责先查 ItemClassTraits。
     */
    void openTarget(const core::DockItem& item);

    /**
     * @brief 切换悬停下标，并在变化时更新指针形状、预览条与（延迟显示的）提示文本。
     * @param index 新的悬停下标，-1 表示无。
     * @note 提示框不在悬停切换的那一刻显示，而是交给 kTipDelayMs 的单次定时器，
     *       避免扫过图标时反复创建 / 移动 tooltip 窗口（右侧停靠会因此掉帧）。
     * @note 光标离开触发图标（index < 0 或切到不显示预览的条目）时，只要它还停在
     *       预览保活带里就保留预览与存续轮询，否则用户穿过图标与预览条之间的间隙时
     *       预览会立刻消失，永远点不到缩略图。
     */
    void updateHover(qsizetype index);

    /**
     * @brief 当前预览的保活带：覆盖「触发图标 → 间隙 → 预览条近边」的窄带（屏幕坐标）。
     * @return 保活带矩形；预览不可见或没有记录锚点图标时返回空矩形。
     * @note 几何由纯函数 dock::previewKeepAliveZone 计算，可无 GUI 单测。
     * @note 保活带只覆盖间隙方向上的通道，**不含预览条整条宽度**：预览条通常比图标宽
     *       一个数量级，一个装下两者的矩形会横向铺满整条 dock，光标沿同排移动就会被误判。
     *       因此「光标是否还该保留预览」要同时看保活带与预览条自身矩形。
     */
    QRect previewKeepAliveZone() const;

    /**
     * @brief 光标是否还该保留预览（屏幕坐标）。
     * @return 预览可见，且光标落在保活带内或预览条自身上返回 true。
     * @note 进入预览条时 dock 会收到 leaveEvent、`underMouse()` 也会变成 false，
     *       存续轮询只能靠它判断「用户还停在预览上」。
     */
    bool cursorOverPreview() const;

    /**
     * @brief 收起预览条并停止存续轮询，同时清空记录下来的触发图标矩形。
     */
    void hidePreview();

    /**
     * @brief 轮询：只有当光标既不在 dock 上也不在保活带 / 预览条上时才收起预览。
     */
    void pollPreviewHover();

    /**
     * @brief 激活预览条里被点中的窗口，然后收起预览。
     * @param handle 目标窗口句柄（HWND 的 quintptr 形式）。
     * @note 激活失败只记 qCWarning 日志，预览照样收起：点过了就不该再挡在桌面上。
     * @note 激活后清掉悬停残留并重排自动隐藏，避免 dock 挂在桌面上不走。
     */
    void activatePreviewWindow(quintptr handle);

    /**
     * @brief 悬停停稳后显示图标名提示。
     * @note 由 m_tipTimer 触发；拖拽中或右键菜单打开时不显示。
     */
    void showHoverTip();

    /**
     * @brief 为每个条目预生成悬停放大可能用到的全部尺寸位图。
     * @note 在 updateScreenGeometry 与回收站换帧时调用，保证 paintEvent 只做缓存查找。
     */
    void warmIconCache();

    // ---- 悬停放大：统一放大内核（高斯曲线 + 挤压布局 + 弹簧平滑） ----

    /**
     * @brief 按当前条目与版面重建放大内核的静态输入。
     * @note 条目增删、换肤改图标边长 / 间距 / 内边距、拖动排序改了分隔符下标之后都要重建，
     *       否则内核按旧宽度摆位，图标与命中会一起错。
     */
    void rebuildMagnifyInput();

    /**
     * @brief 重算本帧放大布局、窗口几何并安排重绘（放大动画的每帧入口）。
     *
     * @details
     * 顺序固定为：读弹簧强度 → 组装内核输入（光标 + slack）→ 求布局 →
     * 按两端增长改窗口几何 → 按量化长度预热背景 → `update()`。
     * 拖拽（内部排序 / 外部拖入）与滑入滑出动画期间强度强制为 0：命中与绘制都回到静止布局。
     *
     * @note 位置动画（`m_slide`）在跑时**只更新布局与重绘，不写窗口几何**：逐帧
     *       `setGeometry` 会与 `QPropertyAnimation("pos")` 抢同一个属性，dock 会先跳到
     *       终点再被拉回。动画结束后由 `resumeMagnify()` 放行。
     * @note 不调用 `warmIconCache()`：图标档位按配置最大倍率预热一次即可，
     *       几何变化只做 setGeometry + 背景预热 + update。
     */
    void updateMagnifyFrame();

    /**
     * @brief 把弹簧平滑后的光标位置喂给放大动画器（换算到条内坐标）。
     * @note 光标坐标要减去首条目的主轴起点：内核的静止布局从 0 开始摆。
     */
    void updateMagnifyCursor();

    /**
     * @brief 光标在条内坐标系里的位置（首条目的主轴起点为 0，单位为逻辑像素）。
     * @return 主轴位置，已夹到 `[0, magnifyCursorSpan()]`；没有条目、没有指针或几何未就绪时返回
     * -1。
     * @note 用**指针屏幕坐标 − 静止矩形起点**换算：窗口悬停变长后局部坐标会整体漂移
     *       `m_frameLeadingShift`，用局部坐标反推会让峰值偏一个 leading，并与绘制 / 命中
     *       （都按变换后的矩形算）对不上，出现「高亮 / 点击的图标」不是放大峰的情况。
     * @note `m_visibleRect` 是静止矩形，天然不受窗口增长影响，这条路径没有反馈。
     */
    qreal magnifyCursorValue() const;

    /**
     * @brief 条内坐标系的主轴总长度（首条目起点到末条目终点）。
     * @return 逻辑像素；没有条目时返回 0。
     * @note 作为光标弹簧的夹取上界：光标扫出条外时放大峰停在最近的一端，不会突然消失。
     */
    qreal magnifyCursorSpan() const;

    /**
     * @brief 当前是否禁止放大（内部拖动 / 外部拖入 / 让位收回中 / 位置动画期间）。
     * @return 禁止返回 true。
     * @note 这些状态下让位偏移、插入位与窗口位置动画都要求静止几何：拖动时放大位移会与
     *       让位叠加，滑入 / 滑出时逐帧 `setGeometry` 会与位置动画抢 `pos`。
     * @note 外部拖入或内部换位提交后，直到让位偏移收敛（`m_resumeMagnifyAfterDrop`）
     *       同样禁止：否则这期间一次鼠标移动就会把强度拉起来，与没归零的 dropShift 叠加。
     */
    bool magnifyBlocked() const;

    /**
     * @brief 拖拽开始：立即把放大强度压到 0 并重算本帧几何。
     * @note 用 snapTo 而不是等弹簧衰减：拖拽的第一帧就必须按静止布局命中，
     *       否则起点一半的图标还带着放大位移，拖动落点会先跳一下。
     */
    void suppressMagnifyForDrag();

    /**
     * @brief 交互结束（拖拽落盘 / 外部拖入让位收回 / 隐藏滑出动画）后把放大强度交还给悬停状态。
     * @note 光标还在窗口上就回到 1：用户往往还停在原处，直接弹回放大才连贯。
     *       用屏幕坐标现算而不是 `underMouse()`：系统拖放刚结束时它的值不可靠。
     * @note 拖拽仍在进行、或有外部拖入、或位置动画还在跑时不做事：这些状态要求强度保持 0。
     */
    void resumeMagnify();

    /**
     * @brief 条目在当前帧的视觉矩形（含本帧窗口位移、放大缩放与平移）。
     * @param index 条目下标；越界或尚未算出本帧布局时退回静止矩形。
     * @note 悬停高亮、运行点、tooltip 与预览锚点都必须用它：静止矩形在放大后中心就变了。
     */
    QRect frameItemRect(qsizetype index) const;

    /**
     * @brief 命中测试：拖拽期间走静止布局，其余走变换后的矩形。
     * @param localPosition 窗口局部坐标。
     * @return 条目下标；未命中返回 -1。
     * @note 两条路径必须分开：外部拖入的插入位与内部排序的落点都以静止矩形为基准。
     */
    qsizetype hitIndexAt(const QPoint& localPosition) const;

    /**
     * @brief 把主轴长度向上量化到背景位图缓存的步长。
     * @param length 本帧主轴长度（逻辑像素）。
     * @return 不小于 length 的量化长度；length 非正时返回 0。
     * @note 逐帧增长的 dock 条长度每帧都不同，按精确尺寸缓存会每帧重新合成背景
     *       （读 3 张图 + 全尺寸画布 + 上传）。量化后缓存条目数 = 增长跨度 / 步长，
     *       绘制时按实际长度拉伸贴图。
     */
    qint32 quantizedBackgroundLength(qint32 length) const;

    /**
     * @brief 按量化后的尺寸预热背景位图（绘制路径外调用）。
     * @param frameRect 本帧窗口矩形（只用它的尺寸与停靠边）。
     */
    void warmBackgroundForFrame(const QRect& frameRect);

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
     * @brief 把动作表里的动作映射到菜单图标的枚举。
     * @param id 动作标识。
     * @return 对应的 `MenuAction`；没有独立图标的动作返回 `Count`（表示不画图标）。
     */
    MenuAction menuActionOf(DockActionId id) const;
    /**
     * @brief 直接打开命中的条目（不弹子 dock）。
     * @param index 条目下标。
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
     * @brief 删除命中的条目（先二次确认）。
     * @param index 条目下标。
     * @note 只有 `isItemDeletable()` 为真的条目才会走到这里。
     */
    void deleteItem(qsizetype index);

    /**
     * @brief 判断条目是否允许从 dock 上删除。
     * @param index 条目下标。
     * @return 下标有效就返回 true（所有条目都可删）；越界返回 false。
     */
    bool isItemDeletable(qsizetype index) const;

    /**
     * @brief 把新的条目列表写回模型并刷新几何与图标缓存（增删改条目的统一出口）。
     * @param items 新列表。
     * @param iconsChanged true 表示图标键（target / iconPath）可能变化，需要重新预热。
     * @note 顺序固定为「setItems → 落盘 → 重算几何 → 预热图标 → 重绘」；抽成一处，
     *       避免新增动作时漏掉其中的某一步（漏 updateScreenGeometry 会留下错位，
     *       漏 warmIconCache 会在首帧按需解析一次图标）。
     */
    void applyItems(QList<core::DockItem> items, bool iconsChanged);

    /**
     * @brief 弹出「图标设置」对话框，保存后写回 dock.json 并刷新图标。
     * @param index 条目下标。
     */
    void openIconSettings(qsizetype index);

    /**
     * @brief 弹出「Dock 设置」窗口；改动即时落盘并应用。
     */
    void openDockSettings();

    /**
     * @brief 打开应用中心（小部件应用 / 图标应用 / 系统应用 / 网址）。
     */
    void openAppCenter();

    /**
     * @brief 释放工作区预留（AppBar detach + 重算几何），不改隐藏状态。
     */
    void releaseWorkAreaReservation();

    /**
     * @brief 自动隐藏由开切关时唤出 dock，并同步 m_lastAutoHide。
     * @param autoHideBefore 切换前的 autoHide 取值。
     * @note 必须在几何重建之后调用：showDock() 朝当前 m_visibleRect 滑，
     *       先唤出再重建会让动画停在旧位置上。
     */
    void revealIfAutoHideTurnedOff(bool autoHideBefore);

    /**
     * @brief 按 reserveWorkArea + autoHide 重新申请 / 释放工作区预留（AppBar）。
     * @note 设置窗口允许运行中切换这两项，因此必须能在 showEvent() 之外调用。
     */
    void refreshWorkAreaReservation();

    /**
     * @brief 延迟落盘设置（连续拖动滑杆 / 点步进器时合并成一次写盘）。
     */
    void scheduleSettingsSave();

    /**
     * @brief 把 settings() 中的布局与行为偏好应用到一个运行中的 dock。
     * @note 几何相关（图标大小 / 间距 / 边距 / 放大倍率）走 applySkin()
     * 重建布局， 其余（隐藏延迟、运行指示、预览、名称提示）由各自的读取点直接查设置；
     * 绘制帧率在这里一并下发（applyFrameRate()）。
     */
    void applySettings();

    /**
     * @brief 应用软件绘制帧率（30/60/90/120）：同步动画定时器并下发给启动台。
     * @param fps 用户选择的帧率（越界值按最近档位收敛）。
     * @note 同时清空慢帧计数并把运行期的自动降档复位到 @p fps 所在的档位：
     *       applySettings() 与设置对话框的「只改帧率」路径都依赖这一点。
     */
    void applyFrameRate(qint32 fps);

    /**
     * @brief 记录一帧绘制耗时；持续超预算时自动降一档帧率。
     * @param costMs 本次 paintEvent 的耗时（毫秒）。
     * @note 只在 dock 可见时统计；超过当前帧预算的 80% 记为慢帧，夹一帧快帧即清零，
     *       连续 kSlowFramesBeforeDowngrade 帧慢帧才降一档（120→90→60→30）。
     *       最低档不再降；用户改档位或改设置会重新从所选档位开始统计。
     */
    void notePaintCost(qint32 costMs);

    /**
     * @brief 申请重绘一帧：动画期间的请求会被合并到「绘制帧率」的节拍上。
     * @note 鼠标移动、弹簧推进等动画路径用它代替直接 update()，否则绘制频率会跟着
     *       鼠标事件率走（120Hz 鼠标就是 120fps），用户选的帧率形同虚设。
     */
    void requestFrameRepaint();

    /**
     * @brief 慢帧计数与降档的实际实现：入口是 notePaintCost()，可见性由调用方判定。
     * @param costMs 本帧耗时（毫秒）。
     */
    void recordPaintCost(qint32 costMs);

    /**
     * @brief 进入「免打扰」：隐藏 dock 后不再随光标贴边唤出。
     * @note dock 隐藏后收不到右键事件，因此恢复只能通过 Alt+D（全局热键）或二次启动；
     *       菜单里只有「隐藏Dock」一项，不存在「显示Dock」的死分支。
     */
    void enterDoNotDisturb();

    /**
     * @brief 取某个菜单动作的图标（已按当前皮肤的文字色染色）。
     * @param action 菜单动作。
     * @return 可解码的图标；缺 SVG 插件时返回空图标，菜单项退回纯文字。
     */
    QIcon actionIcon(MenuAction action) const;

    /**
     * @brief 弹出「添加子条目」对话框，成功后写入 dock.json 并刷新。
     * @param folderIndex Folder 条目在主列表中的下标。
     */
    void addChildItem(qsizetype folderIndex);

    /**
     * @brief 弹出「删除子条目」子菜单，选中后写入 dock.json 并刷新。
     * @param folderIndex Folder 条目在主列表中的下标。
     */
    void removeChildItem(qsizetype folderIndex);

    /**
     * @brief 打开全屏启动台；首次打开时先在后台线程建立索引。
     *
     * @details
     * 首次调用加载 `launchpad.json`，并用 QtConcurrent 在后台线程执行
     * `LaunchPadModel::rebuildIndex()`（扫描开始菜单、桌面与 PATH，本机数百毫秒量级），
     * 完成后经 QFutureWatcher::finished 回到 GUI 线程才创建窗口、绑定数据源并显示，
     * 因此点击「启动台」不会卡住 dock 的绘制与自动隐藏定时器。
     * 之后每次调用只做 `refresh()` + `showOnCursorScreen()`，复用同一个窗口。
     *
     * @note 索引构建期间重复触发只记日志并返回，不排队第二次扫描。
     */
    void openLaunchPad();

    /**
     * @brief 打开应用中心并把选中的条目写进启动台（启动台的「添加图标」）。
     * @note 与 openAppCenter() 共用同一个对话框，区别只在 itemChosen 的去向：
     *       这里交给 LaunchPadController，不再往 dock 里加图标。
     */
    void openAppCenterForLaunchPad();
    /**
     * @brief 让系统弹确认框后清空回收站，并在结束后刷新图标。
     */
    void emptyRecycleBin();

    /**
     * @brief 回收站空 / 满变化：切换图标帧并重绘。
     * @param full 新状态。
     */
    void onRecycleBinFullChanged(bool full);

    /**
     * @brief 运行中进程集合变化：重新计算哪些已固定条目在运行，并在变化时重绘。
     */
    void updateRunningState();

    /**
     * @brief 取条目目标的进程路径键（.lnk 先解析为 exe），结果按 target 缓存。
     * @param target 条目目标。
     * @return 路径键；无法解析（UWP、URI、失效快捷方式）时返回空串。
     */
    QString targetKey(const QString& target);

    /**
     * @brief 条目是否显示运行指示点。
     * @param item 条目。
     * @return 仅 App 条目且其目标进程有可切换窗口时返回 true。
     */
    bool isItemRunning(const core::DockItem& item) const;

    // ---- 外部文件拖入（资源管理器 / 桌面 → dock 或 Folder 菜单） ----

    /**
     * @brief 拖拽进入 / 离开 dock：切状态、停悬停效果、抑制自动隐藏。
     * @param active 是否有可接受的拖拽压在窗口上。
     * @note 进入时清掉悬停 / 提示 / 预览，否则它们会和让位动画抢同一块区域；
     *       离开时收回额外槽并让动画归零，再把自动隐藏交还给状态机。
     */
    void onExternalDragActiveChanged(bool active);

    /**
     * @brief 拖动过程中的位置更新：重算落点是「插入新图标」「加入 Folder」还是「加入启动台」。
     * @param globalPosition 光标屏幕坐标（由 UrlDropHandler 提供）。
     * @note 每次 DragMove 都会进来，这里只做几次矩形比较与目标偏移赋值，不做 IO。
     */
    void onExternalDragMoved(const QPoint& globalPosition);

    /**
     * @brief 外部路径被释放：按落点加入启动台、追加 Folder 子项或插入新条目，然后落盘。
     * @param paths 去重后的本地路径。
     * @param globalPosition 松手时的光标屏幕坐标（只在从未收到 DragMove 时用于兜底算落点）。
     * @note 落点取最后一次拖动帧的 `m_dropInsertIndex` / `m_dropFolderIndex` /
     *       `m_dropLaunchpadIndex`：用户看到的就是那个占位块或角标。此时
     *       `dragActiveChanged(false)` 已收回额外槽并重新居中，按松手坐标重算会落在
     *       另一套几何上，边界附近差一格。
     */
    void onPathsDropped(const QStringList& paths, const QPoint& globalPosition);

    /**
     * @brief 把路径追加成某个 Folder 条目的子项（去重、落盘、刷新已打开的菜单）。
     * @param folderIndex Folder 条目在主列表中的下标。
     * @param paths 待追加的本地路径。
     * @return 真的追加了至少一项返回 true。
     */
    bool appendChildrenToFolder(qsizetype folderIndex, const QStringList& paths);

    /**
     * @brief 在指定插入下标处放入新条目（去重、落盘、重算几何）。
     * @param insertIndex 插入下标，0..条目数；越界会夹取到合法范围。
     * @param paths 待插入的本地路径。
     * @return 真的插入了至少一条返回 true。
     */
    bool insertItemsAt(qsizetype insertIndex, const QStringList& paths);

    /**
     * @brief FolderMenu 拖入后的回调：把路径追加到该菜单对应的 Folder。
     * @param paths 去重后的本地路径。
     * @note FolderMenu 只负责接收拖放，写模型统一在本类里做。菜单对应的 Folder **按 id
     *       现查**：菜单打开期间 dock 顶层条目可能被插入 / 删除 / 重排，打开时记住的下标
     *       会指错条目。
     */
    void onFolderMenuPathsDropped(const QStringList& paths);

    /**
     * @brief 关闭并销毁当前打开的文件夹子菜单。
     * @note 统一走 `dismiss()` + `deleteLater()`：调用点可能在 FolderMenu 自己的事件回调里，
     *       同步 delete 会析构调用栈上的对象。
     */
    void closeFolderMenu();

    /**
     * @brief 按条目 id 查当前下标。
     * @param id 条目 id；空串直接返回 -1。
     * @return 主列表中的下标；找不到返回 -1。
     */
    qsizetype itemIndexById(const QString& id) const;

    /**
     * @brief 光标是否真的压在 dock 窗口上（按屏幕坐标现算）。
     * @return 光标在窗口矩形内返回 true。
     * @note 系统拖放期间 `underMouse()` 不可靠（Drop 后可能仍为 false），而「dock 该不该
     *       排隐藏」直接影响用户能不能松手，因此这里按 `QCursor::pos()` 现算。
     */
    bool cursorOverDock() const;

    /**
     * @brief 命中测试：光标是否落在某个 Folder 图标上。
     * @param localPosition 窗口局部坐标。
     * @return Folder 条目下标；不是 Folder 或落在间距 / 内边距上时返回 -1。
     */
    qsizetype folderIndexAt(const QPoint& localPosition) const;

    /**
     * @brief 命中测试：光标是否落在启动台图标上。
     * @param localPosition 窗口局部坐标。
     * @return 启动台条目下标；不是启动台或落在间距 / 内边距上时返回 -1。
     * @note 拖到启动台图标上是「把应用加进启动台」：dock 里不新增图标，落位是启动台的
     *       最小空白网格（见 LaunchPadController::addFromPathsAtFirstFreeSlot）。
     */
    qsizetype launchpadIndexAt(const QPoint& localPosition) const;

    /**
     * @brief 当前容器落点的条目下标（Folder 或启动台）。
     * @return 有容器落点时返回该条目下标；插入模式或没有落点时返回 -1。
     * @note 两种容器落点共用同一套高亮环 + 「＋」角标，绘制与命中都读这一个入口。
     */
    qsizetype dropBadgeIndex() const;

    /**
     * @brief 计算插入下标：主轴方向上「中心在光标之前」的条目数。
     * @param localPosition 窗口局部坐标。
     * @return 0..条目数（插到末尾时等于条目数）。
     * @note 用的是**未叠加让位偏移**的图标矩形：平移只影响观感，不参与命中，否则
     *       让位动画会让落点自己追着自己跑。
     */
    qsizetype insertionIndexAt(const QPoint& localPosition) const;

    /**
     * @brief 一个格子沿主轴的步进：图标边长 + 间距。
     * @return 逻辑像素；版面还没初始化时退回布局的图标边长加默认间距。
     */
    qreal dropSlotStride() const;

    /**
     * @brief 插入下标对应的占位格子（完整图标边长，不受分隔符宽度影响）。
     * @param insertIndex 插入下标，0..条目数。
     * @return 占位块矩形（窗口局部坐标）；条目为空或参数非法时返回空矩形。
     * @note 分隔符在布局里只占 `dividerWidth` 宽，直接拿它的 `iconRect()` 当占位块会窄一截；
     *       这里统一按「起点取自该条目、边长取图标边长」算。追加（下标 == 条目数）时用
     *       最后一个条目的真实右 / 下边缘加一个间距当起点。
     */
    QRect dropSlotRect(qsizetype insertIndex) const;

    /**
     * @brief 切换落点模式并刷新逐条目目标偏移。
     * @param folderIndex 命中的 Folder 下标，-1 表示插入模式。
     * @param insertIndex 插入下标（仅插入模式使用）。
     * @param launchpadIndex 启动台条目下标（仅容器落点使用；非负表示加进启动台）。
     * @note 三个下标互斥：folderIndex < 0 且 launchpadIndex < 0 才是插入模式。
     * @note 只在落点真的变化时重算目标偏移；窗口几何只与「本次拖拽是否要过插入位」有关，
     *       在 Folder / 启动台 / 插入模式之间来回切换**不会**改几何（见 reserveDropSlot）。
     */
    void setDropTarget(qsizetype folderIndex, qsizetype insertIndex, qsizetype launchpadIndex = -1);

    /**
     * @brief 为插入位展开一格（幂等，只在首次进入插入模式时改几何）。
     * @note 展开后**整次拖拽期间都保留**：拖拽在 Folder 与插入位之间扫动时不反复
     *       `updateScreenGeometry()`（那会连带 setGeometry / 预热图标 / 预热背景 / AppBar）。
     */
    void reserveDropSlot();

    /**
     * @brief 收回为插入位多留的那一格（幂等）。
     * @note 只能在让位动画收敛（偏移全为 0、占位块已淡出）之后调用：提前收回会把还在
     *       退回途中的尾部图标裁到窗口外。
     */
    void releaseDropSlot();

    /**
     * @brief 按当前落点重写每个条目的目标偏移（插入点之后的条目让开一个格子）。
     */
    void refreshDropOffsetTargets();

    /**
     * @brief 内部拖动开始：清零让位偏移并启动共享的收敛定时器。
     */
    void beginDragShift();

    /**
     * @brief 落点变化后重算「拖到该位置」的逐条目目标偏移。
     */
    void refreshDragOffsetTargets();

    /**
     * @brief 松手：按 FLIP 把当前绘制位置接到重排后的版面，再收敛到 0。
     * @param from 原下标。
     * @param to 目标下标。
     * @note 内部拖动与外部拖入共用 m_dropOffsets / m_dropAnimTimer，但两条路径互斥。
     * @note 本函数内部会调用 endPress()（释放鼠标抓取、清拖动状态），调用方不要再调一次。
     */
    void commitDragReorder(qsizetype from, qsizetype to);

    /**
     * @brief
     * 中断拖动：清掉让位偏移并停表，避免邻居永久停在让位后的位置。

     */
    void cancelDragShift();

    /**
     * @brief 让位动画的定时步进：`m_dropOpen` 与逐条目偏移向目标值收敛。
     * @note 缓动是帧率无关的指数衰减（时间常数 kDropAnimTauMs），到位后自动停表。
     */
    void advanceDropAnimation();

    /**
     * @brief 清空外部拖入的全部状态（不改几何：调用方随后会按新条目数重算）。
     */
    void resetDropState();

    // ---- 小部件宿主与全局快捷键 ----

    /**
     * @brief 把 `HostSupervisor` 的全部信号接到本类的处理函数。
     * @note 只接线，不做任何命令调用：命令一律由菜单或快捷键槽发出。
     */
    void connectHostSignals();

    /**
     * @brief 首次显示时拉起宿主并注册全局热键。
     * @note 只做一次（`m_hostStarted` 守卫）；测试可用 `setHostAutoStartForTesting()` 关掉拉起。
     */
    void startHostAndHotkeys();

    /**
     * @brief 按当前 `settings().hotkeys` 重新注册 6 个全局热键。
     * @note 先 `unregisterAll()`：改键后旧组合必须立刻释放，否则新的注册会与自己冲突。
     * @note 空串表示禁用，但**仍然**对空序列调一次 `registerHotkey()`：注销失败时它会返回
     *       false（该热键仍在系统里独占按键），这里只记日志、不静默当成「已禁用」。
     */
    void registerGlobalHotkeys();

    /**
     * @brief 记录并把当前皮肤（id + 用户覆盖的圆角 / 透明度）转发给宿主。
     * @note 传的是**用户覆盖值**（-1 表示跟随皮肤），不是皮肤折算后的最终值：宿主按同一
     *       口径自己算，dock 与宿主才不会各算一份而出现半档差异。
     * @note 宿主未就绪时不发命令：`HostProtocolChannel` 对每条未就绪的请求都会回
     *       `not_ready`，换肤期间刷屏日志没有意义。就绪时由 `onHostReady()` 补发一次。
     */
    void pushSkinToHost();

    /**
     * @brief 宿主状态变化：更新缓存状态，`GaveUp` 时清掉不可信的实例缓存。
     * @param state 新状态。
     * @note 不弹模态框：dock 正在被使用，弹窗会打断操作；需要用户动作的提示只进右键菜单。
     */
    void onHostStateChanged(widgets::HostSupervisor::HostState state);

    /**
     * @brief 握手完成：先转发皮肤，再同步一次实例列表（契约 §4）。
     * @param pid 宿主进程 id（只用于日志）。
     * @param widgetTypes 宿主声明支持的类型名。
     */
    void onHostReady(qint32 pid, QStringList widgetTypes);

    /**
     * @brief 实例列表变化：更新缓存（Alt+W 取反、菜单勾选态、隔离项都从这里取）。
     * @param instances 全量实例列表。
     */
    void onWidgetInstancesChanged(const QList<widgets::WidgetInstance>& instances);

    /**
     * @brief 实例被崩溃隔离：记日志并记住原因，供菜单里的「重试 / 移除」提示。
     * @param instanceId 实例 id。
     * @param reason 宿主给出的可读原因。
     */
    void onInstanceQuarantined(const QString& instanceId, const QString& reason);

    /**
     * @brief 全局热键触发：把执行推迟到下一轮事件循环。
     * @param action 被触发的动作。
     * @note 信号来自原生事件过滤器（`WM_HOTKEY` 分发），在里面同步弹菜单或模态对话框会
     *       重入消息循环，因此统一 `QTimer::singleShot(0, ...)` 之后再执行。
     */
    void onHotkeyActivated(win::HotkeyAction action);

    /**
     * @brief 执行一个快捷键动作（已在事件循环里，不再是原生消息回调）。
     * @param action 目标动作。
     */
    void performHotkeyAction(win::HotkeyAction action);

    /**
     * @brief 切换 dock 的显示 / 隐藏（复用现有的 `hideDock()` / `showDock()`）。
     */
    void toggleDockVisibility();

    /**
     * @brief 根据缓存实例取反后显示 / 隐藏全部小部件（Alt+W 与菜单项共用）。
     * @note 宿主未运行或还没有实例时只给一条非模态提示，不弹对话框。
     */
    void toggleWidgetsVisibility();

    /**
     * @brief 读取桌面图标当前状态并取反（Alt+I）。
     * @note `DesktopIcons::isVisible()` 返回 `std::optional<bool>`：`nullopt` 表示**查询失败**
     *       （资源管理器未运行 / COM 不可用），与「当前是隐藏的」是两件事。失败时只记 warning
     *       并给一条非模态提示，绝不 `value_or(true)` 之后盲目翻转。
     */
    void toggleDesktopIcons();

    /**
     * @brief 打开 Windows 设置（`ms-settings:`）。
     */
    void openSystemSettings();

    /**
     * @brief 在光标处显示一条非模态提示并记日志。
     * @param text 提示文本（已翻译）。
     * @note 宿主未运行、桌面图标切换失败这类「用户需要知道但不该被弹窗打断」的场景用它。
     */
    void showTransientHint(const QString& text);

    /**
     * @brief 缓存实例是否全部可见。
     * @return 缓存非空且每一项都可见时返回 true；缓存为空返回 false。
     */
    bool allWidgetsVisible() const;

    /**
     * @brief 让某个类型的小部件出现在桌面上：已有实例就显示它，没有才请求宿主新建。
     * @param type 小部件类型。
     * @param toggleVisibility true 时把已有实例的显隐取反（dock 图标点击语义）；
     *        false 时只保证它可见（应用中心「加到桌面」语义）。
     * @return 命中了已有实例返回 true；已发出（或已有在途）新建请求返回 false。
     * @note 去重不能只看 `m_widgetInstances`：它要等宿主推 `widget.changed` 才更新，
     *       连点两次会在回包前重复发 `widget.add`，真的建出两个窗口。
     */
    bool showOrCreateWidget(widgets::WidgetType type, bool toggleVisibility);

    /**
     * @brief 构建右键菜单的内容（与 `contextMenuEvent` 完全一致，抽出来是为了可测）。
     * @param menu 目标菜单。
     * @param index 右键命中的条目下标，-1 表示空白处。
     */
    void buildContextMenu(QMenu& menu, qsizetype index);

    /**
     * @brief dock 当前停靠的屏幕边。
     * @return 停靠边，取自 settings().edge，底、顶、左、右四条边都支持。
     * @note 子 dock 弹出方向、AppBar 预留与自动隐藏统一从这里取值；
     *       布局方向由 DockLayout::orientationFor() 按同一条边推导，两处必须一致。
     */
    Qt::Edge dockEdge() const;

    /**
     * @brief dock 所在屏幕的物理边界（`QScreen::geometry()`）。
     * @return 屏幕矩形；没有屏幕信息时退回最近一次算出的物理屏边界（m_revealArea）。
     * @note 自动隐藏的目标位置用它而不是可用区域：可用区域在底部任务栏之上，
     *       而 dock 是置顶窗口，停在那里会被画在任务栏上，表现为「只下沉了一点」。
     */
    QRect screenBounds() const;

    /**
     * @brief 判断矩形是否落在 dock 所在屏之外的其它屏上。
     * @param rect 待检查的屏幕坐标矩形。
     * @return 与任一其它屏相交返回 true。
     * @note 隐藏态不能整块落到相邻屏上：dock 是置顶窗口，不会被裁剪，
     *       会完整地贴在隔壁屏上并且可以点击。
     */
    bool intersectsOtherScreen(const QRect& rect) const;

protected:
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

    /**
     * @brief 把条目从 from 移到 to（内存中重排，不落盘）。
     * @param from 源下标。
     * @param to 目标下标。
     */
    void moveItem(qsizetype from, qsizetype to);

    /**
     * @brief 拖拽结束后把当前条目顺序写回配置。
     */
    void saveItems();

    /**
     * @brief 结束按下/拖拽状态并释放鼠标抓取。
     * @note 拖到窗口外松手、右键菜单、隐藏等路径都必须调用，否则会一直禁止自动隐藏。
     */
    void endPress();

    /**
     * @brief 获取当前条目数量。
     * @return 与 QList::size() 一致的数量，供布局与命中测试复用。
     */
    qsizetype itemCount() const;

    /**
     * @brief 安排一次延迟隐藏（鼠标离开后调用）。
     */
    void scheduleHide();

    /**
     * @brief 取消待执行的隐藏（鼠标回到窗口时调用）。
     */
    void cancelHide();

    /**
     * @brief 立即隐藏：沿停靠边移出屏幕，只保留 kPeekPx 像素作为唤出触发条。
     * @note 同时收起窗口预览并清空悬停状态：预览条依附于 dock，dock 收起后它不能单独
     *       留在桌面上；悬停下标不清零的话，再唤出时光标若还停在同一图标上，
     *       `updateHover()` 会在 `index == m_hoverIndex` 处早退，预览与提示不再弹出。
     */
    void hideDock();

    /**
     * @brief 立即唤出：把窗口移回完全显示的位置。
     */
    void showDock();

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
    /// 设置窗口是否已经打开：Alt+T 是全局热键，模态嵌套事件循环里仍会触发
    bool m_settingsDialogOpen{false};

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
    win::AppBar m_appBar;                   ///< 工作区预留（仅在关闭自动隐藏时启用）
    win::RecycleBinMonitor m_recycleBin;    ///< 回收站空 / 满监听，只在配置含回收站条目时启动
    win::RunningAppsMonitor m_runningApps;  ///< 可切换窗口监听，驱动运行指示
    ThumbnailView m_thumbnail;              ///< 悬停时显示的 DWM 窗口预览条
    /// 触发当前预览的图标矩形（**屏幕坐标**），保活带的起点；预览未显示时为空。
    /// 用屏幕坐标是因为预览条是独立顶层窗口，无法用 dock 的客户区坐标换算
    QRect m_previewAnchor;
    FolderMenu* m_folderMenu{nullptr};  ///< 当前展开的文件夹子 dock（nullptr 表示无）
    /// 当前展开的 FolderMenu 对应的 Folder **条目 id**（空串表示没有打开）。
    /// 不用下标：菜单打开期间 dock 顶层条目可能被插入 / 删除 / 重排，下标会指错条目
    QString m_folderMenuId;
    /// 启动台协调者：模型、窗口、后台索引与落盘的唯一所有者
    LaunchPadController m_launchPad;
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
    bool m_externalDragActive{false};  ///< 是否有可接受的拖拽正压在 dock 上
    /// 指示器（占位块 / Folder 角标 / 让位偏移）是否可见：拖离与松手时立刻关掉，
    /// 但**不清落点**——松手落库要用最后一次拖动帧的下标
    bool m_dropIndicatorActive{false};
    /// 最后一次拖动帧的落点模式：true 是「插入新图标」，false 是「加入 Folder」
    bool m_dropInsertMode{false};
    /// 最后一次拖动帧的插入下标 0..条目数；-1 表示本次拖拽还没有落点
    qsizetype m_dropInsertIndex{-1};
    /// 最后一次拖动帧命中的 Folder 下标；-1 表示不是 Folder 落点
    qsizetype m_dropFolderIndex{-1};
    /// 最后一次拖动帧命中的启动台图标下标；-1 表示不是启动台落点
    qsizetype m_dropLaunchpadIndex{-1};
    /// 为插入位临时多留的槽数（0 或 1）：拖动期间 dock 条会先长出一格放占位块
    qsizetype m_dropExtraSlots{0};
    qreal m_dropOpen{0.0};             ///< 占位块展开进度 0..1（让位动画的驱动量）
    QList<qreal> m_dropOffsets;        ///< 逐条目沿主轴的让位偏移（外部拖入 + 内部换位共用）
    QList<qreal> m_dropOffsetTargets;  ///< 逐条目的目标偏移（按重排后版面求差，可为任意像素数）
    QTimer m_dropAnimTimer;            ///< 让位动画定时器（按有效帧率步进）
    /// 运行期实际帧率：绘制持续超预算时自动降档
    qint32 m_effectiveRenderFps{60};
    /// 连续超预算帧数：达到阈值触发一次降档后清零
    qint32 m_slowPaintFrames{0};
    /// 当前帧节拍（毫秒）：= 1000 / 有效帧率，requestFrameRepaint() 用它合并重绘
    qint32 m_frameIntervalMs{kDefaultFrameIntervalMs};
    /// 帧节奏单次定时器：动画期间的重绘请求合并到它的超时上
    QTimer m_framePacer;
    /// 上一次 paintEvent 的单调时钟：算「离下一帧还差多少」
    QElapsedTimer m_lastPaintClock;
    QTimer m_tipTimer;  ///< 图标名提示框的延迟显示定时器（单次）
    /// 预览条的存续轮询：鼠标从图标移到预览条上时 dock 会收到 leaveEvent，
    /// 靠它判断「是否还停在 dock 或预览条范围内」，避免刚移过去预览就消失
    QTimer m_previewTimer;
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
    qreal m_lastWarmedDpr{0.0};  ///< 上一次预热使用的像素比，变化时清空旧位图缓存
    qint32 m_warmedMinSize{-1};  ///< 上一次预热的图标尺寸下界（范围变化时清缓存）
    qint32 m_warmedMaxSize{-1};  ///< 上一次预热的图标尺寸上界（范围变化时清缓存）
    /// 上一次预热使用的图标描边色（换肤改文字色时要丢弃旧染色位图）
    QRgb m_lastIconTint{0};
    /// 帧计时探针：采样缓冲与批量日志输出都收在它内部
    FrameTimingProbe m_frameProbe;

    /// 全局快捷键注册器：构造时安装原生事件过滤器，首次显示后才注册具体组合
    QScopedPointer<win::GlobalHotkey> m_hotkeys;

    /// 外观转发记账：最近一次推给小部件宿主的皮肤与覆盖值（随后者一起析构）
    DockAppearanceSync m_appearance;
    /// 小部件宿主缓存与监督者；**必须声明在成员列表最后**：成员按逆序析构，
    /// 它的析构会结束宿主进程并可能再发状态变化，此时上面所有成员（皮肤、模型、探针）
    /// 必须仍然有效，否则会崩在 Release 的析构路径上
    DockWidgetHost m_widgetHost;

    /// Dock 条与屏幕边缘的最小留白（逻辑像素）。
    static constexpr qint32 kScreenMargin = 32;
    /// 鼠标离开到开始隐藏的延迟（毫秒）。
    static constexpr qint32 kHideDelayMs = 450;
    /// 预览条存续轮询间隔（毫秒）：120ms 足够跟手，又不会空转太频繁。
    static constexpr qint32 kPreviewPollMs = 120;
    /// 悬停停稳到显示图标名提示的延迟（毫秒）：扫过图标时不弹提示。
    static constexpr qint32 kTipDelayMs = 350;
    /// 提示框相对文字宽度的额外余量（边框 + 内边距，逻辑像素）。
    /// 它决定右侧停靠时锚点左移多少：估小了提示框仍会压住图标与光标，
    /// 掉帧会复现，因此宁可略大；换字体或系统缩放后要复核右侧边的帧计时。
    static constexpr qint32 kTipPaddingEstimate = 28;
    /// 显示 / 隐藏位移动画时长（毫秒）。
    static constexpr qint32 kSlideDurationMs = 180;
    /// 贴边轮询间隔（毫秒）：隐藏态唤出与贴边唤出后的收起判定共用。
    static constexpr qint32 kRevealPollMs = 60;
    /// 让位动画的指数衰减时间常数（毫秒）：3 倍时间常数 ≈ 135ms，落在 120–160ms 区间。
    static constexpr qreal kDropAnimTauMs = 45.0;
    /// 连续慢帧达到这个数量才降一档绘制帧率：约 0.2–0.5 秒的持续压力，排除偶发抖动。
    static constexpr qint32 kSlowFramesBeforeDowngrade = 20;
    /// 默认帧节拍（毫秒）：60 帧/秒，与 DockSettings 的 renderFps 默认值一致。
    static constexpr qint32 kDefaultFrameIntervalMs = 16;
    /// 帧节拍的调度容差（毫秒）：只差这么点就当本帧已到期，避免定时器抖动把节拍越拖越慢。
    static constexpr qint32 kFramePaceToleranceMs = 2;
    /// 动画判稳阈值：偏移小于半个像素、展开进度误差小于 1% 就吸附到目标值并停表。
    static constexpr qreal kDropOffsetEpsilon = 0.5;
    static constexpr qreal kDropOpenEpsilon = 0.01;
    /// 背景位图沿主轴量化的步长（逻辑像素）：逐帧变长时按它复用缓存再拉伸绘制。
    /// 步长越小越平滑、缓存条目越多（缓存上限 32 条）；16px 时 3 个图标的全部增长
    /// 只占 8–12 条，不会触发整表清空，拉伸比例通常 < 5%。
    static constexpr qint32 kBackgroundQuantumPx = 16;
};
}  // namespace my_dock::ui
