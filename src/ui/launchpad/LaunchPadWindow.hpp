/**
 * @file   LaunchPadWindow.hpp
 * @brief  LaunchPad 全屏网格启动器窗口：壁纸背景、流式网格与键盘导航。
 *
 * @details
 * 窗口层只依赖 `launcher::LaunchPadSource` 接口（见 src/launcher/LaunchPadModel.hpp）：
 * 条目、过滤结果与外观设置全部来自数据源，本窗口不扫描开始菜单、不落盘。
 * 因此它可以脱离数据层实现单独编译与测试（tests/auto/ui/widget/tst_launchpadwindow.cpp
 * 用纯内存假数据源）。
 *
 * 布局是「流式自动换行 + 竖向滚动」的单页网格：列数由
 * `放置区域宽度 ÷ 槽位宽度` 自动算出，行数随条目内容增长，没有行列数配置。
 *
 * 交互约定：
 * - Esc 关闭：只 `close()` 隐藏本窗口，不结束进程；关闭时发出 closed()；
 * - PageUp / PageDown 与鼠标滚轮按一屏 / 一行上下滚动；
 * - 方向键在网格内移动选中项：左右键按线性顺序移动（行末右 = 下一行首格、行首左 = 上一行
 *   末格），上下键按整行移动；没有相邻格子时保持选中项不动，不回跳到首尾；
 * - Enter / 空格启动选中项，鼠标单击条目同样启动；启动前调用 `source->recordLaunch()`，
 *   启动后发出 entryLaunched()；
 * - 没有搜索框：上下方向键、PageUp / PageDown、回车与 Esc 都用于结果导航与启动，
 *   左右方向键在网格里左右移动选格。
 *
 * 右键菜单与批量编辑（实现见 LaunchPadWindowActions.cpp）：
 * - 空白处菜单：「设置面板」「批量编辑」「添加图标」，分别发出 settingsRequested()、
 *   切换批量编辑、发出 addIconRequested()；
 * - 图标菜单：「打开」「打开文件位置」「图标设置」「删除图标」，删除与图标设置只发信号，
 *   确认框由上层弹；
 * - 批量编辑态下每个图标右上角画 ✕（删除，红）与 ✎（编辑，蓝灰）两个角标，
 *   角标优先于图标本体命中；空白处左键或右键都会退出批量编辑；
 * - 数据源一条条目都没有时整屏居中提示「右键空白处添加图标」，不画任何格子或占位方块。
 *
 * 外部拖入（从桌面 / 资源管理器拖文件或快捷方式进来）：
 * - 拖放事件交给 `UrlDropHandler` 统一判定（只接本地文件、Copy 语义、拖入状态通知），
 *   本窗口只接它的 dragMoved / dragActiveChanged / pathsDropped 三个信号；
 * - 拖动中在光标所在流式格子画虚线占位格，其后的条目按流式网格整体后移一格（跨行也重排），
 *   约 140ms ease-out 过渡；拖离时占位格淡出、条目回到原位；
 * - 预览期间内容高度与滚动范围按「条目数 + 1 格」计算、绘制裁剪区向下多一格，保证被让位的
 *   末行与末尾追加位的占位格不会被裁掉（松手 / 拖离后恢复真实条目数）；
 * - 拖动期间不画悬停高亮、选中高亮与批量编辑角标（角标态本身也会被退出）；
 * - 松手时先收掉预览，再发 entriesDropped(paths, insertionIndex)：插入下标按 model 顺序解释
 *   （0..条目数），等于条目数表示追加到末尾；窗口不改数据，落盘由上层控制器负责。
 *
 * 日志类别为 `mydock.launcher`，与数据层共用同一个类别名，一次打开即可看到两侧输出。
 *
 * @note
 * - 窗口无边框、透明背景、置顶、不进任务栏与 Alt+Tab；几何在每次 showEvent 按光标所在屏幕
 *   重算，覆盖任务栏所在区域。
 * - **显示期间吃掉整个屏幕的鼠标输入**：透明顶层窗口（WA_TranslucentBackground）在 Windows 上
 *   按像素 alpha 做命中测试，alpha 为 0 的像素会把鼠标消息透给下层窗口。因此 paintEvent 每帧
 *   先铺一层 alpha = 1 的底色（见 kInputFloorAlpha），背景不透明度调到 0（视觉全透明）时
 *   也依然挡住桌面上被盖住的应用 —— 用户必须先退出启动台才能操作下面的窗口。
 * - 图标位图与壁纸位图都在绘制路径之外生成：壁纸在下一轮事件循环里解码，图标按帧分批
 *   预热（每轮最多 kIconWarmBatch 个）。首帧未预热到的格子画占位方块，paintEvent 内
 *   绝不解析图标、不做磁盘 IO。
 * - `m_iconCache` 同时承担负缓存：解析失败的条目也写入空位图，避免每帧重试 shell 解析。
 * - 配色来自 `render::SkinSpec`（见 render/Skin.hpp），由 DockWindow 在换肤时通过 setSkin()
 *   下发；未下发时用 SkinLoader::defaultSpec() 兜底，保证默认构造也能正常绘制。
 *
 * @warning 不要在 paintEvent 里解析图标或解码壁纸：那会带来每帧几十毫秒的抖动。
 */
#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QLoggingCategory>
#include <QMetaType>
#include <QPixmap>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <memory>

#include "launcher/LaunchPadModel.hpp"
#include "render/Skin.hpp"
#include "render/SkinLoader.hpp"
#include "ui/common/IconWarmCache.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "win/shell/IconLoader.hpp"

class QCloseEvent;
class QContextMenuEvent;
class QEvent;
class QHideEvent;
class QKeyEvent;
class QMenu;
class QMouseEvent;
class QPaintEvent;
class QPainter;
class QResizeEvent;
class QShowEvent;
class QWheelEvent;

/// 启动台窗口的日志分类（窗口与它的动作 TU 共用一份声明，定义在 LaunchPadWindow.cpp）。
Q_DECLARE_LOGGING_CATEGORY(lcLaunchpad)

// 菜单与批量编辑的信号以条目为参数：声明成元类型，接收方（上层控制器、用例的 QSignalSpy）
// 才能通过 QVariant 取到条目副本，也可以用队列连接。
Q_DECLARE_METATYPE(my_dock::launcher::LaunchEntry)

namespace my_dock::ui
{
/**
 * @brief LaunchPad 全屏网格启动器窗口。
 *
 * @details 条目来源与过滤规则由数据源决定，窗口只负责布局、绘制与交互。
 */
class LaunchPadWindow final : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief 构造启动台窗口：初始化窗口标志与背景刷新去抖定时器。
     * @param parent 父窗口；默认无父对象，启动台作为独立顶层窗口存在。
     */
    explicit LaunchPadWindow(QWidget* parent = nullptr);

    /**
     * @brief 析构窗口。
     */
    ~LaunchPadWindow() override;

    Q_DISABLE_COPY(LaunchPadWindow)

    /**
     * @brief 绑定数据源（不取得所有权）。
     * @param source 数据源；传 nullptr 时窗口清空并显示空态，不会崩溃。
     * @note 绑定后立即按 `filter("")` 重建索引、滚动偏移归零并重新预热图标位图。
     */
    void setSource(launcher::LaunchPadSource* source);

    /**
     * @brief 获取当前数据源。
     * @return 数据源指针；未绑定时为 nullptr。
     */
    launcher::LaunchPadSource* source() const;

    /**
     * @brief 获取过滤后的条目总数。
     * @return 当前过滤结果长度。
     */
    qsizetype itemCount() const;

    /**
     * @brief 应用皮肤：替换配色并立即重绘。
     * @param skin 当前生效的皮肤（已叠加用户透明度 / 圆角覆盖）。
     * @note 只取 `colors` 里的配色，网格与滚动条的尺寸仍由本类的布局常量决定，
     *       换肤不会改变布局，因此不需要重算几何或重新预热图标。
     */
    void setSkin(const render::SkinSpec& skin);

    /**
     * @brief 设置 dock 当前停靠边，决定滑入/滑出的方向。
     * @param edge dock 所在屏幕边。
     * @note 只影响下一次 show 的动画方向；窗口可见时改边不会打断当前动画。
     */
    void setDockEdge(Qt::Edge edge);

    /**
     * @brief 设置软件绘制帧率（30/60/90/120），同步入场与拖入让位定时器。
     * @param fps 绘制帧率；越界值按最近档位收敛。
     * @note 只改步进间隔，不打断正在播放的动画（下一次 update 起按新间隔推进）。
     */
    void setRenderFps(qint32 fps);

#if defined(MYDOCK_TESTING)
    // ---- 测试观察接口：只在定义了 MYDOCK_TESTING 的测试目标里可见 ----

    /**
     * @brief 获取选中项在过滤结果中的下标。
     * @return 全局下标；没有选中项时为 -1。
     */
    qsizetype selectedIndex() const;

    /**
     * @brief 用内存条目替换数据源（测试用：不碰真实索引与配置文件）。
     * @param entries 全量条目列表。
     * @note 内部建一个只存在于测试目标里的假数据源并 `setSource()` 到它；
     *       窗口不拥有条目列表之外的任何资源，用例结束时随窗口一起销毁。
     */
    void setEntriesForTesting(const QList<launcher::LaunchEntry>& entries);

    /**
     * @brief 改写假数据源里的外观设置（测试用：不影响真实配置文件）。
     * @param settings 新设置。
     * @note 只写设置、不触发额外刷新（数据源尚未绑定时会顺带绑定）；用例自己决定何时
     *       调用 refresh()，才能断言「改设置后刷新会重绘背景 / 重算放置区域」。
     */
    void setSettingsForTesting(const launcher::LaunchPadSettings& settings);

    /**
     * @brief 当前是否处于批量编辑模式。
     * @return 批量编辑态返回 true。
     */
    bool isBatchEditing() const;

    /**
     * @brief 构建与 contextMenuEvent 相同内容的右键菜单，但不 exec()。
     * @param globalIndex 右键命中的条目全局下标；-1（或越界）表示空白处。
     * @return 新建的菜单，父对象是本窗口；调用方负责释放。
     * @note 空白处菜单会顺带退出批量编辑（与真实右键一致），因此可以直接
     *       用 `createContextMenuForTesting(-1)` 断言「空白处右键退出批量编辑」。
     */
    QMenu* createContextMenuForTesting(qsizetype globalIndex);

    /**
     * @brief 窗口坐标命中测试（等价于单击时用的那套判断）。
     * @param position 窗口坐标。
     * @return 命中的条目全局下标；未命中返回 -1。
     */
    qsizetype hitTestForTesting(const QPoint& position) const;

    /**
     * @brief 取某个格子（条目下标）的中心点。
     * @param pageLocalIndex 条目下标（单页布局下与全局下标等价），从 0 开始。
     * @return 窗口坐标下的格子中心；没有该格子时返回空点。
     */
    QPoint cellCenterForTesting(qsizetype pageLocalIndex) const;

    /**
     * @brief 用例专用：当前竖向滚动偏移（像素，向下滚为正）。
     */
    qint32 scrollOffsetForTesting() const;

    /**
     * @brief 用例专用：最大可滚动偏移（0 表示一屏放得下）。
     */
    qint32 maxScrollForTesting() const;

    /**
     * @brief 用例专用：直接设置滚动偏移（走与滚轮相同的夹取逻辑）。
     */
    void setScrollOffsetForTesting(qint32 offset);

    /**
     * @brief 用例专用：直接开关批量编辑模式（等价于点空白处菜单里的「批量编辑」）。
     */
    void setBatchEditingForTesting(bool enabled);

    /**
     * @brief 用例专用：网格列数（只由放置区域宽度与格子宽度决定，与条目数无关）。
     */
    qsizetype gridColumnsForTesting() const;

    /**
     * @brief 用例专用：放置区域的矩形（窗口坐标）。
     */
    QRect gridAreaForTesting() const;

    /**
     * @brief 用例专用：模拟「右键菜单刚收起」的空白单击屏蔽窗口。
     * @param milliseconds 从现在起屏蔽多久（0 = 立即恢复）。
     */
    void suppressBlankClickForTesting(qint64 milliseconds);

    /**
     * @brief 取某个条目的批量编辑角标中心点。
     * @param globalIndex 条目全局下标。
     * @param editBadge true 取 ✎（编辑）角标，false 取 ✕（删除）角标。
     * @return 窗口坐标下的角标中心；批量编辑未开启时角标矩形为空，返回 (0, 0)。
     * @note 调用前先用 isBatchEditing() 确认已进入批量编辑模式。
     */
    QPoint badgeCenterForTesting(qsizetype globalIndex, bool editBadge) const;

    /**
     * @brief 取某个条目的批量编辑角标矩形。
     * @param globalIndex 条目全局下标。
     * @param editBadge true 取 ✎（编辑）角标，false 取 ✕（删除）角标。
     * @return 窗口坐标下的角标矩形；批量编辑未开启或下标越界时返回空矩形。
     * @note 用例据此在格子里找「不在角标上」的点，从而验证批量编辑只接管角标区域。
     */
    QRect badgeRectForTesting(qsizetype globalIndex, bool editBadge) const;

    /**
     * @brief 用例专用：背景位图的重载次数。
     * @return reloadBackground() 真正重新生成背景位图的累计次数。
     * @note 只在 MYDOCK_TESTING 目标里可见：用来断言「设置变化后背景会按新参数重绘」，
     *       无头平台上壁纸可能取不到，因此也不该用像素颜色做断言。
     */
    qint32 backgroundReloadCountForTesting() const;

    /**
     * @brief 用例专用：当前背景位图的生成键。
     * @return 缓存键；背景尚未成功生成时为置空串。
     * @note 键里包含路径、窗口尺寸、像素比与模糊强度（不透明度只在绘制时叠加，
     *       不进键），用例据此断言「改模糊后键会变、改不透明度后键不变」。
     */
    QString backgroundKeyForTesting() const;

    /**
     * @brief 用例专用：最近一次绘制壁纸时用的背景不透明度。
     * @return 0–100 的百分比；最近一次绘制走的是「无壁纸 → 深色渐变」兜底时返回 -1。
     * @note 只在 MYDOCK_TESTING 目标里可见，供用例在 `grab()` 后断言「绘制确实用了新
     *       不透明度」；生产代码不读它。
     */
    qint32 lastPaintedBackgroundOpacityForTesting() const;

    /**
     * @brief 用例专用：右侧滚动条轨道矩形（窗口坐标）。
     * @return 轨道矩形；内容一屏放得下时为空矩形。
     */
    QRect scrollBarRectForTesting() const;

    /**
     * @brief 取网格区内一个确定不属于任何格子与角标的空白点。
     * @return 窗口坐标下的空白点；找不到时退回网格区中心。
     */
    QPoint blankPointForTesting() const;

    /**
     * @brief 用例专用：外部拖动当前的插入下标。
     * @return 插入下标（0..条目数）；没有外部拖拽或占位已收回时返回 -1。
     */
    qint32 dropInsertionIndexForTesting() const;

    /**
     * @brief 用例专用：让位动画进度。
     * @return 0（未让位）..1（条目已整体后移一格）。
     */
    qreal dropAnimationProgressForTesting() const;

    /**
     * @brief 用例专用：动画定时器的当前步进间隔。
     * @return 入场 / 拖入让位定时器共用的间隔（毫秒）；两者本应一致。
     * @note setRenderFps() 只改间隔，用例据此断言 30/60/90/120 映射到 33/16/11/8ms。
     */
    qint32 animationFrameIntervalForTesting() const;

    /**
     * @brief 用例专用：当前虚线占位格的矩形。
     * @return 窗口坐标下的占位格；没有预览态时为空矩形。
     */
    QRect dropPreviewCellRectForTesting() const;

    /**
     * @brief 用例专用：某个条目当前的绘制矩形（含让位插值）。
     * @param index 条目下标。
     * @return 绘制矩形；越界或没有该格子时为空矩形。
     */
    QRect drawnCellRectForTesting(qsizetype index) const;

    /**
     * @brief 用例专用：当前绘制裁剪区（预览期间比放置区域向下多一格）。
     * @return 窗口坐标下的绘制范围。
     */
    QRect dropPaintAreaForTesting() const;

    /// 用例专用：显式打开波浪动画（测试构建默认关闭，避免干扰鼠标坐标用例）
    void setSlideAnimationEnabledForTesting(bool enabled);
    /// 用例专用：当前是否在播放入场 / 退场动画
    bool slideAnimationActiveForTesting() const;
    /// 用例专用：冻结动画进度后读取某格可见度（1 = 在位，0 = 完全滑出）
    qreal cellSlideVisibilityForTesting(qsizetype index) const;
    /// 用例专用：把动画时间推进到指定毫秒（不依赖真实等待）
    void setSlideElapsedForTesting(qint64 ms);
    /// 用例专用：某一格当前的滑入/滑出位移
    QPoint cellSlideOffsetForTesting(qsizetype index) const;
#endif  // MYDOCK_TESTING

public slots:
    /**
     * @brief 按光标所在屏幕铺满显示启动台。
     * @note 与直接 show() 等价，只是额外保证窗口拿到键盘焦点。
     */
    void showOnCursorScreen();

    /**
     * @brief 按全量索引重建视图：回到顶部、重新预热图标，并按新设置刷新背景。
     */
    void refresh();

signals:
    /**
     * @brief 窗口已关闭（Esc、启动条目或外部 close() 都会发出）。
     */
    void closed();

    /**
     * @brief 用户点了空白处菜单的「设置面板」。
     */
    void settingsRequested();

    /**
     * @brief 用户点了空白处菜单的「添加图标」。
     * @note 具体弹文件选择框还是应用中心由上层决定，窗口层不创建任何添加窗口。
     */
    void addIconRequested();

    /**
     * @brief 用户要求修改某条目的图标（图标菜单「图标设置」或批量编辑的 ✎）。
     * @param entry 被操作的条目（副本）。
     */
    void iconSettingsRequested(const launcher::LaunchEntry& entry);

    /**
     * @brief 用户把某个图标拖到了新位置（启动台支持拖动排序）。
     * @param from 条目下标（在过滤结果里）。
     * @param slot 目标网格槽位（0 起，允许空网格）。
     * @note 窗口不改数据：调用方负责把条目放到该槽位并落盘，然后 refresh()。
     */
    void entryMoveRequested(qsizetype from, qint32 slot);

    /**
     * @brief 用户把外部文件 / 快捷方式拖进启动台并松手。
     * @param paths 去重后的本地路径（保持拖拽里的顺序），由 UrlDropHandler 判定过存在性。
     * @param insertionIndex 插入下标（0..当前条目数）：新条目出现在该下标处，
     *        等于条目数表示追加到末尾。按窗口当前展示顺序给出（即当前过滤结果里的下标）。
     * @note 窗口不改数据：接收方负责建条目、去重与落盘，然后 refresh()。
     */
    void entriesDropped(const QStringList& paths, qint32 insertionIndex);

    /**
     * @brief 用户要求删除某条目（图标菜单「删除图标」或批量编辑的 ✕）。
     * @param entry 被操作的条目（副本）。
     * @note 窗口不弹确认框：是否确认、怎么落盘都由上层决定。
     */
    void entryDeleteRequested(const launcher::LaunchEntry& entry);

    /**
     * @brief 某个条目已被启动（单击图标、回车 / 空格、图标菜单「打开」都会发出）。
     * @param entry 被启动的条目（副本）。
     * @note 窗口已经调用过 `source->recordLaunch()`，接收方只需刷新统计或常用排序，
     *       不要在这里再累加一次计数。
     */
    void entryLaunched(const launcher::LaunchEntry& entry);

protected:
    /**
     * @brief 右键：空白处弹空白菜单，命中图标则弹图标菜单。
     * @param event 右键事件。
     * @note 菜单 `exec()` 期间会阻塞，本函数返回时用户已经选完或点掉了菜单；
     *       构建细节与动作见 LaunchPadWindowActions.cpp。
     */
    void contextMenuEvent(QContextMenuEvent* event) override;

    /**
     * @brief 绘制输入不透明底、壁纸背景（按 backgroundOpacity 叠加不透明度）、网格、
     *        选中高亮、滚动条与空态文案。
     * @param event 绘制事件。
     * @note 第一笔固定是 alpha = 1 的整窗底色：它不是视觉元素，而是「命中测试不出窗口」的
     *       保证。删掉它或改成 alpha 0 会让背景不透明度为 0 时启动台变成点得穿的透明层。
     */
    void paintEvent(QPaintEvent* event) override;

    /**
     * @brief 显示时按屏幕几何定位、重建壁纸与图标缓存，并让窗口拿到键盘焦点。
     * @param event 显示事件。
     */
    void showEvent(QShowEvent* event) override;

    /**
     * @brief 隐藏时清掉拖动状态与批量编辑态。
     * @param event 隐藏事件。
     */
    void hideEvent(QHideEvent* event) override;

    /**
     * @brief 关闭时只隐藏窗口并发出 closed()，不结束进程。
     * @param event 关闭事件。
     */
    void closeEvent(QCloseEvent* event) override;

    /**
     * @brief 尺寸变化时重算布局，并把壁纸与图标刷新推迟到去抖定时器。
     * @param event 尺寸事件。
     */
    void resizeEvent(QResizeEvent* event) override;

    /**
     * @brief 处理窗口级按键：Esc、PageUp / PageDown、方向键、Enter 与空格。
     * @param event 键盘事件。
     */
    void keyPressEvent(QKeyEvent* event) override;

    /**
     * @brief 左键按下：记下拖动起点，超过阈值后进入拖动排序。
     * @param event 鼠标事件。
     */
    void mousePressEvent(QMouseEvent* event) override;

    /**
     * @brief 更新悬停高亮；按住左键移动时更新拖动落点并重绘拖动脏区。
     * @param event 鼠标移动事件。
     */
    void mouseMoveEvent(QMouseEvent* event) override;

    /**
     * @brief 左键单击条目时启动它。
     * @param event 鼠标按键事件。
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

    /**
     * @brief 鼠标离开窗口时清除悬停高亮。
     * @param event 离开事件。
     */
    void leaveEvent(QEvent* event) override;

    /**
     * @brief 滚轮滚动：按行上下移动内容（向下滚看后面还没露出的条目）。
     * @param event 滚轮事件。
     */
    void wheelEvent(QWheelEvent* event) override;

private:
    /**
     * @brief 设置无边框、透明、置顶、不占任务栏等窗口标志。
     */
    void initWindowFlags();

    /**
     * @brief 把窗口铺满光标所在屏幕（含任务栏区域）。
     */
    void updateScreenGeometry();

    /**
     * @brief 取当前设置；未绑定数据源时返回一份默认设置。
     * @return 设置的只读引用。
     */
    const launcher::LaunchPadSettings& settings() const;

    /**
     * @brief 取图标边长（逻辑像素），并保证是正数。
     * @return 夹紧后的图标边长。
     */
    qint32 iconExtent() const;

    /**
     * @brief 取实际绘制用的图标边长。
     * @return 按可用区缩小后的边长；布局尚未计算过时退回设置值。
     * @note 高 DPI 缩放下逻辑屏幕会明显变小，图标需要跟着缩，否则网格放不下。
     */
    qint32 renderIconExtent() const;

    /**
     * @brief 按当前尺寸与设置重算放置区域、网格与滚动条的几何。
     * @note 纯计算，可在 resizeEvent 内调用。
     */
    void updateLayout();

    /**
     * @brief 按条目数（外部拖入预览期间再多一格）重算内容高度、可滚动范围、排版原点与滚动条。
     * @note 条目数或预览插入下标变化后调用；预览期间多算的一格保证被让位的末行与
     *       末尾追加位的占位格都在可绘制、可滚动范围内。
     * @note 开头会重建槽位缓存（见 `rebuildSlotCache()`）：`indexAt()` / `insertionIndexAt()`
     *       依赖它，因此条目集合变化后必须调用本函数。
     */
    void updateContentExtent();

    /**
     * @brief 重建「槽位 → 条目下标」缓存与已占槽位列表。
     * @note 命中测试与拖入落点都按槽位查表：条目可以占用不连续的槽位（中间留空），
     *       但每次鼠标移动都扫一遍全表会让命中退化成 O(n)。
     * @note 缓存内容只依赖条目集合，但调用点在每次 `updateContentExtent()` 开头：该函数由
     *       `updateLayout()`（每次 resize）与拖入预览路径反复触发，重建是 O(n) 的列表写入，
     *       换来命中与落点的 O(1)。
     */
    void rebuildSlotCache();

    /**
     * @brief 当前绘制裁剪区：放置区域，外部拖入预览期间向下多一格。
     * @return 窗口坐标下的裁剪矩形。
     */
    QRect paintClipRect() const;

    /**
     * @brief 请求一次去抖后的背景与图标刷新。
     * @note 用单次定时器（kBackgroundRefreshDelayMs）把读盘解码壁纸推迟：resizeEvent /
     *       showEvent 都不阻塞首帧，首帧允许先显示深色渐变；滑杆连续拖动时只有最后一次
     *       请求会真正解码（前面的都被 restart 掉）。窗口不可见时到点直接跳过，不做读盘。
     */
    void scheduleBackgroundRefresh();

    /**
     * @brief 按当前背景状态决定是否用系统模糊兜底。
     */
    void applyWindowBlurBackdrop();

    /**
     * @brief 按当前壁纸路径与窗口尺寸重新生成背景位图（键未变化时直接返回）。
     * @note 只在成功后才记录缓存键，失败时保持键为空，下一次 resize / show 会重试。
     */
    void reloadBackground();

    /**
     * @brief 排入一次分帧图标预热：从第一个条目开始，每轮最多解析一批。
     * @note 会在开始新一轮预热前做两件事：把解析失败留下的空位图剔除（给失败条目
     *       一次重试机会，频率受用户动作限制而不是每帧重试）、检查缓存上限，
     *       超限就整体清空重建（见 kMaxIconCacheEntries）。
     */
    void scheduleIconWarm();

    /**
     * @brief 预热一小批图标，未完成时用 QTimer::singleShot(0) 继续下一批。
     * @note 窗口隐藏时直接返回（没人看得见，也可能是启动台已关闭），下次 showEvent
     *       的 refresh() 会重新排一次。解析失败同样写入空位图（负缓存），
     *       下一轮预热时被剔除重试；缓存达到上限就结束本轮，剩余格子保持占位。
     */
    void warmIconBatch();

    /**
     * @brief 按当前绘制范围与滚动偏移，把条目排成「自动换行」的流式布局。
     * @param index 条目在过滤结果里的下标。
     * @return 格子矩形（窗口坐标）；越界返回空矩形。
     * @note 行高固定为 m_cellSize 高，超出绘制范围的部分靠 m_scrollOffset 滚入视野。
     */
    QRect flowCellRect(qsizetype index) const;

    /**
     * @brief 条目的网格槽位。
     * @param index 条目下标。
     * @return 槽位（0 起）；数据源没给槽位时退回「按下标紧排」，越界返回 -1。
     */
    qint32 slotOf(qsizetype index) const;

    /**
     * @brief 名称行占用的高度（不显示名称时为 0）。
     * @return 逻辑像素高度。
     * @note 图标在槽位「图标区」居中与槽位尺寸都用它，必须共用同一实现。
     */
    qint32 labelExtent() const;

    /**
     * @brief 某个条目在当前拖动状态下的绘制矩形（含让位平移与被拖条目的光标位移）。
     * @param index 条目下标。
     * @return 格子矩形；越界返回空矩形。
     * @note 图标矩形与角标都从它派生，拖动时三者的位置才不会错位。
     */
    QRect drawnCellRect(qsizetype index) const;

    /**
     * @brief 滚动到指定偏移（自动夹在 [0, m_maxScroll]）。
     * @param offset 目标偏移，向下滚为正。
     */
    void setScrollOffset(qint32 offset);

    /**
     * @brief 命中测试：给出窗口坐标下的条目全局下标。
     * @param position 窗口坐标。
     * @return 全局下标；未命中或落在网格外返回 -1。
     * @note 动画期间格子在平移，绘制坐标与静止矩形不一致，因此一律判为未命中。
     */
    qsizetype indexAt(const QPoint& position) const;

    /**
     * @brief 拖动落点：把窗口坐标映射成「插入到第几个条目」。
     * @param position 窗口坐标。
     * @return 落点槽位（0 起，允许空网格）；落在放置区域之外返回 -1。
     * @note 空网格是有效落点：图标会被放到那个格子上（中间允许留空）。
     */
    qint32 dropSlotAt(const QPoint& position) const;

    /**
     * @brief 外部拖入的插入下标：把窗口坐标映射成「新条目出现在第几个条目之前」。
     * @param position 窗口坐标。
     * @return 插入下标（0..条目数）；空网格返回 0，网格外按最近端夹取。
     * @note 判定规则在 launcher::insertionIndexFor()（纯几何，可单测）。
     */
    qint32 insertionIndexAt(const QPoint& position) const;

    /**
     * @brief 插入下标对应的「虚线占位格」矩形。
     * @param insertion 插入下标（0..条目数）。
     * @return 格子矩形；下标越界返回空矩形。
     * @note 下标等于条目数时取「最后一个条目后面一格」；空网格取第 0 格。
     */
    QRect dropPreviewCellRect(qint32 insertion) const;

    /**
     * @brief 画外部拖入的虚线占位格（按动画进度淡入 / 淡出）。
     * @param painter 绘制器。
     */
    void drawDropPlaceholder(QPainter& painter);

    /**
     * @brief 外部拖拽位置变化：重算插入下标并按需推进让位动画。
     * @param globalPosition 光标屏幕坐标。
     */
    void onExternalDragMoved(const QPoint& globalPosition);

    /**
     * @brief 外部拖拽进入 / 离开：进入时压掉悬停、选中与批量编辑，离开时收回占位。
     * @param active 是否压着一个会被接受的拖拽。
     */
    void onExternalDragActiveChanged(bool active);

    /**
     * @brief 外部拖拽松手：用松手坐标重新算插入下标并发出 entriesDropped。
     * @param paths 去重后的本地路径。
     * @param globalPosition 松手位置（屏幕坐标）。
     */
    void onExternalPathsDropped(const QStringList& paths, const QPoint& globalPosition);

    /**
     * @brief 清掉外部拖拽的占位与动画状态。
     */
    void resetDropPreview();

    /**
     * @brief 启动让位动画定时器（已在跑时不重启，避免时间基准抖动）。
     */
    void startDropAnimation();

    /**
     * @brief 推进一帧让位动画：按实际经过时间收敛到 0 / 1，到端点后停表。
     */
    void advanceDropAnimation();

    /**
     * @brief 把窗口坐标映射成网格槽位（行 × 列 + 列）。
     * @param position 窗口坐标。
     * @return 槽位下标；落在放置区域之外返回 -1。
     */
    qint32 slotAtPosition(const QPoint& position) const;

    /**
     * @brief 拖动中图标中心点（窗口坐标）。
     * @return 图标中心；未在拖动中时返回空点。
     * @note 落点判定用图标中心而不是光标：用户抓图标的边角拖动时，两者能差半格，
     *       用光标会出现「图标看着在目标格上，松手却落回原格」。
     */
    QPoint dragCenter() const;

    /**
     * @brief 绘制一个格子（高亮、图标、名称）。
     * @param painter 绘制上下文。
     * @param pageLocalIndex 条目下标（单页布局下与全局下标等价）。
     * @param forceDraw true 时跳过「必须落在放置区域内」的裁剪判断。
     * @note 拖动中的图标即使被拖出放置区域也要完整绘制，所以由调用方在裁剪区外用
     *       forceDraw=true 再画一次。
     */
    void drawCell(QPainter& painter, qsizetype pageLocalIndex, bool forceDraw = false);

    /**
     * @brief 画右侧滚动条（轨道 + 滑块，只在内容超出一屏时出现）。
     * @param painter 绘制器。
     * @note 滑块高度按「可见高度 / 内容高度」比例算，位置按当前滚动偏移映射。
     */
    void drawScrollBar(QPainter& painter);

    /**
     * @brief 拖动时把放置区域的网格画出来（含空网格），让用户看清能放到哪些格子。
     * @param painter 绘制器。
     * @note 只在拖动期间绘制，格数上限 = 可见行 × 列，开销可忽略。
     */
    void drawDragGrid(QPainter& painter);

    /**
     * @brief 让拖动网格缓存失效（布局、滚动、换肤后必须重画）。
     */
    void invalidateDragGridCache();

    /**
     * @brief 拖动时按需重绘：只重画被拖图标走过的地方与目标格。
     * @note 上一次的脏矩形保存在 m_lastDragDirtyRect 里，由本函数自己擦除。
     */
    void repaintDragArea();

    /**
     * @brief 应用过滤词（当前只以空串调用，等价于展示全量）：调用数据源过滤、清空选中并刷新视图。
     * @param query 查询词；空串表示全部条目。
     */
    void applyFilter(const QString& query);

    /**
     * @brief 选中指定全局下标，必要时滚动到该条目可见。
     * @param index 全局下标；越界会被钳制。
     */
    void setSelection(qsizetype index);

    /**
     * @brief 在网格内移动选中项，按槽位跨越行边界。
     * @param rowDelta 行方向增量（-1 上、+1 下）。
     * @param columnDelta 列方向增量（-1 左、+1 右）。
     * @note 左右键按线性下标移动（行末右 = 下一行首格，行首左 = 上一行末格）；
     *       没有相邻格子（首个条目之上、末尾之后、首个/末个条目之外）时保持不动。
     */
    void moveSelection(qsizetype rowDelta, qsizetype columnDelta);

    /**
     * @brief 启动当前选中项。
     * @param allowDefault true 时在「还没有选中项」时兜底为第一条（Enter 用）；
     *        false 时不兜底（空格键用，避免在没有选中项时替用户猜）。
     * @note 空过滤结果下两个键都不做任何事。
     */
    void activateSelection(bool allowDefault);

    /**
     * @brief 启动指定条目：记录启动次数、打开目标，然后关闭窗口。
     * @param index 全局下标。
     */
    void activateEntry(qsizetype index);

    /**
     * @brief 批量编辑角标的种类。
     */
    enum class BadgeKind : qint32
    {
        None,    ///< 未命中任何角标
        Delete,  ///< 「✕」删除角标（红）
        Edit,    ///< 「✎」图标设置角标（蓝灰）
    };

    /**
     * @brief 角标命中结果。
     */
    struct BadgeHit
    {
        qsizetype globalIndex{-1};        ///< 命中条目的全局下标；-1 表示未命中
        BadgeKind kind{BadgeKind::None};  ///< 命中的角标种类
    };

    /**
     * @brief 构建右键菜单（按皮肤配色，未 exec()）。
     * @param globalIndex 命中的条目全局下标；-1 或越界表示空白处。
     * @return 新建菜单，父对象为本窗口；调用方负责 exec() 与释放。
     * @note 空白处会先退出批量编辑（用户点空白处就是要结束批量操作）。
     */
    QMenu* createContextMenu(qsizetype globalIndex);

    /**
     * @brief 往菜单里填空白处的三项动作。
     * @param menu 目标菜单。
     */
    void buildBlankMenu(QMenu& menu);

    /**
     * @brief 往菜单里填某个图标上的动作。
     * @param menu 目标菜单。
     * @param globalIndex 条目的全局下标，调用方已保证在范围内。
     */
    void buildEntryMenu(QMenu& menu, qsizetype globalIndex);

    /**
     * @brief 进入 / 退出批量编辑模式。
     * @param enabled true 进入（画角标），false 退出（角标消失）。
     * @note 状态没变化时直接返回，不会重复 `update()`。
     */
    void setBatchEditing(bool enabled);

    /**
     * @brief 取批量编辑角标的边长。
     * @return 图标边长的 22%，夹在 [kBadgeMinSize, kBadgeMaxSize] 之间。
     */
    qint32 badgeExtent() const;

    /**
     * @brief 计算某个格子里图标的矩形（与绘制用的是同一套几何）。
     * @param pageLocalIndex 条目下标（单页布局下与全局下标等价）。
     * @return 图标矩形（窗口坐标）；格子为空时返回空矩形。
     */
    QRect entryIconRect(qsizetype pageLocalIndex) const;

    /**
     * @brief 计算某个角标的矩形：从图标右上角内缩，删除在上、编辑在下。
     * @param pageLocalIndex 条目下标（单页布局下与全局下标等价）。
     * @param kind 角标种类。
     * @return 角标矩形（窗口坐标）；`BadgeKind::None` 或没有该格子时返回空矩形。
     */
    QRect badgeRect(qsizetype pageLocalIndex, BadgeKind kind) const;

    /**
     * @brief 画一个格子的两个角标（只在批量编辑态下画）。
     * @param painter 绘制上下文。
     * @param pageLocalIndex 条目下标（单页布局下与全局下标等价）。
     * @note 由 drawCell() 在网格裁剪的上下文里调用，角标随格子一起绘制。
     */
    void drawBadges(QPainter& painter, qsizetype pageLocalIndex);

    /**
     * @brief 角标命中的条目与种类。
     * @param position 窗口坐标。
     * @return 命中结果；未进入批量编辑或没命中任何角标时 globalIndex 为 -1。
     */
    BadgeHit badgeAt(const QPoint& position) const;

    /**
     * @brief 若命中角标则发出对应的删除 / 编辑信号。
     * @param position 窗口坐标。
     * @return 命中并处理了返回 true；此时调用方不得再按图标本体启动条目。
     */
    bool activateBadgeAt(const QPoint& position);

    /**
     * @brief 启动一个条目：记录启动次数、打开目标、发出 entryLaunched() 并收起窗口。
     * @param entry 条目副本（菜单可能开得比列表变更更久，因此不做下标的延迟解析）。
     */
    void launchEntry(const launcher::LaunchEntry& entry);

#if defined(MYDOCK_TESTING)
    /**
     * @brief 取网格区内一个不属于任何格子与角标的空白点。
     * @return 窗口坐标；网格铺满找不到空白时退回网格区中心。
     */
    QPoint blankAreaPoint() const;
#endif                                             // MYDOCK_TESTING
    launcher::LaunchPadSource* m_source{nullptr};  ///< 数据源；不拥有所有权
#if defined(MYDOCK_TESTING)
    /// 注入条目的内存数据源（仅测试目标）：setEntriesForTesting() 用它顶替真实数据源
    std::unique_ptr<launcher::LaunchPadSource> m_testSource;
    qint32 m_backgroundReloadCount{0};  ///< 背景真正重新生成过几次（仅测试目标读）
    /// 最近一次绘制壁纸时叠加的不透明度（仅测试目标读；-1 表示最近一次绘制没有壁纸）
    qint32 m_lastPaintedBackgroundOpacity{-1};
#endif                             // MYDOCK_TESTING
    win::IconLoader m_iconLoader;  ///< shell 图标解析与按尺寸缓存
    /// 图标位图缓存（条目 id × 边长 × 像素比）；值为空位图表示解析失败（负缓存）
    IconWarmCache m_iconCache;
    /// 用户从系统多图标里选定的那一个（按条目 id 索引；仅 iconIndex >= 0 且无自定义图标时使用）
    QHash<QString, QPixmap> m_indexedIcons;
    QPixmap m_background;     ///< 壁纸背景位图（按窗口尺寸与像素比生成）
    QString m_backgroundKey;  ///< 背景位图的生成键，用于判断缓存是否失效
    /// 背景 / 图标刷新去抖定时器：连续请求只解码最后一次
    QTimer m_backgroundRefreshTimer;
    QList<launcher::LaunchEntry> m_filtered;  ///< 当前过滤结果（数据源返回的副本）
    /// 槽位（网格格子序号）→ 条目下标；条目槽位可以不连续，命中测试按它 O(1) 查表
    QHash<qint32, qsizetype> m_slotToIndex;
    /// 已被占用的槽位，升序；拖入落点计算直接用它，不再逐次扫描条目
    QList<qint32> m_occupiedSlots;
    qint32 m_maxSlot{-1};  ///< 最大已占槽位；内容高度按它算（-1 表示没有条目）

    qsizetype m_warmCursor{0};              ///< 分帧预热游标：下一个待预热的条目下标
    bool m_warmScheduled{false};            ///< 是否已经排入下一批预热，避免重复排队
    bool m_backgroundFailureLogged{false};  ///< 本轮壁纸失败是否已记过警告，避免重试刷屏
    qsizetype m_selected{-1};               ///< 选中项在过滤结果中的下标，-1 表示无
    qsizetype m_hoverIndex{-1};             ///< 悬停项在过滤结果中的下标，-1 表示无
    /// 是否处于批量编辑模式：图标右上角画 ✕ / ✎ 角标，角标优先于图标本体命中
    bool m_batchEditing{false};
    /// 数据源的全量索引是否非空：决定空态文案是「右键空白处添加图标」还是「没有匹配的应用」
    /// （绘制路径每帧都要判断，因此在 applyFilter() 里算好缓存，不在 paintEvent 里调 entries()）
    bool m_sourceHasEntries{false};

    /// 右侧滚动条：轨道宽、滑块的厚度，以及与绘制范围的间距
    static constexpr qint32 kScrollBarWidth = 6;
    static constexpr qint32 kScrollBarGap = 14;
    /// 拖动时虚线网格相对格子的内缩量（与实格高亮的内缩保持同一量级）
    static constexpr qint32 kDragGridInset = 4;
    /// 右键菜单收起后忽略空白单击的时间窗（毫秒）：避免菜单项点击被当成「点空白关闭」
    static constexpr qint64 kBlankClickSuppressAfterMenuMs = 350;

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

    /// 入场 / 退场波浪动画的阶段
    enum class SlidePhase
    {
        Idle,     ///< 没有动画
        Opening,  ///< 正在滑入
        Closing,  ///< 正在滑出，结束后才真正 hide
    };

    /// 启动滑入或滑出：opening=true 入场，false 退场（先快照当前可见度再反向）
    void startSlideAnimation(bool opening);
    /// 推进波浪动画；退场结束时真正 close()
    void advanceSlideAnimation();
    /// 停表并复位动画状态（hide / 重新 show 时调用）
    void stopSlideAnimation();
    /// 某一格当前可见度：1 = 在位，0 = 完全滑出屏幕
    qreal cellSlideVisibility(qsizetype index) const;
    /// 某一格当前的滑入/滑出位移
    QPoint cellSlideOffset(qsizetype index) const;
    /// 波浪动画是否可用（测试构建默认关闭，避免干扰鼠标用例）
    bool slideAnimationEnabled() const;
    /// 动画期间忽略输入：命中测试仍按静止网格，放行会点到已经滑走的格子
    bool slideAnimationBlocksInput() const;

    SlidePhase m_slidePhase{SlidePhase::Idle};
    QTimer m_slideTimer;            ///< 波浪动画帧定时器（步进由 setRenderFps() 决定）
    QElapsedTimer m_slideClock;     ///< 波浪动画的单调时钟
    qint64 m_slideElapsedMs{0};     ///< 当前动画已推进的毫秒数
    QList<qreal> m_slideStartOpen;  ///< 退场开始时每格的可见度快照
    bool m_allowClose{false};       ///< 退场完成后的第二次 close 才真正接受
    /// 入场等待首帧：窗口还没画出来时不推进动画时钟（退场 / 停表时必须清掉）
    bool m_slidePending{false};
    Qt::Edge m_dockEdge{Qt::BottomEdge};  ///< dock 停靠边，决定滑动方向
#ifdef MYDOCK_TESTING
    bool m_slideAnimationEnabledForTesting{false};  ///< 测试里显式打开波浪动画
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

    /// 背景 / 图标刷新去抖时长（毫秒）：滑杆连续拖动时只解码最后一次，肉眼几乎无感。
    static constexpr qint32 kBackgroundRefreshDelayMs = 120;
    /// 滚轮一格（120 单位）对应滚动一行：1 表示一格滚一行
    static constexpr qint32 kWheelStepUnit = 120;
    /// 格子左右内边距（逻辑像素）。
    static constexpr qint32 kCellPadH = 12;
    /// 格子上下内边距（逻辑像素）。
    static constexpr qint32 kCellPadV = 10;
    /// 图标与名称之间的间距（逻辑像素）。
    static constexpr qint32 kLabelGap = 8;
    /// 图标边长下限（逻辑像素），避免配置为 0 时算出空矩形。
    static constexpr qint32 kMinIconSize = 16;
    /// 选中高亮圆角（逻辑像素）。
    static constexpr qint32 kCellRadius = 10;
    /// 输入不透明底的最低 alpha：透明顶层窗口按像素 alpha 做命中测试，alpha 完全为 0 的像素
    /// 会把鼠标事件透给下层窗口。每帧铺一层 alpha = 1 的底色（肉眼不可见），保证背景不透明度
    /// 调到 0 时启动台依然吃掉整个屏幕的鼠标输入。1 是能达到该目的的最小值，不要再往 0 调。
    static constexpr qint32 kInputFloorAlpha = 1;
    /// 每轮事件循环最多预热几个图标：4–6 个约等于一帧不变卡（shell 解析单个数毫秒）。
    static constexpr qsizetype kIconWarmBatch = 5;
    /// 图标缓存条目上限：超出后在下一轮预热开始时整体清空重建（简单、确定性）。
    /// 条目多、一屏放不下时才触发；清空后重新分帧预热，表现是首帧画占位再补齐。
    static constexpr qsizetype kMaxIconCacheEntries = 256;
    /// 批量编辑角标边长相对图标边长的比例（百分比）。
    static constexpr qint32 kBadgeScalePercent = 22;
    /// 角标边长下限（逻辑像素）：再小就点不准了。
    static constexpr qint32 kBadgeMinSize = 18;
    /// 角标边长上限（逻辑像素）：大图标下按钮不该变成一块膏药。
    static constexpr qint32 kBadgeMaxSize = 32;
    /// 两个角标之间的垂直间距（逻辑像素）。
    static constexpr qint32 kBadgeGap = 3;
    /// 外部拖入让位动画时长（毫秒）：用户要求 120–160ms 的 ease-out。
    static constexpr qint32 kDropShiftDurationMs = 140;
    /// 让位动画帧间隔（毫秒）：约 60fps，和现有拖动重绘同一量级。
    static constexpr qint32 kDropAnimationFrameMs = 16;
    /// 启动台滑入/滑出：单格动画时长 350ms、逐格延迟 25ms（延迟总量封顶 400ms）
    static constexpr qint32 kSlideCellDurationMs = 350;
    static constexpr qint32 kSlideCellStaggerMs = 25;
    /// 波浪动画帧间隔（毫秒）
    static constexpr qint32 kSlideFrameMs = 16;
    /// 逐格延迟总量上限（毫秒）：条目很多时也把整段入场控制在 ~0.75 秒
    static constexpr qint32 kMaxSlideStaggerMs = 400;
    /// 外部拖入预览比真实条目多占的格子数：让位要整体后移一格，末尾还要留一格放占位。
    static constexpr qsizetype kPreviewExtraCells = 1;
};
}  // namespace my_dock::ui
