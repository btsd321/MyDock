/**
 * @file   WidgetWindow.hpp
 * @brief  小部件窗口基类：置底、拖动、锁定穿透、缩放档位与跟随皮肤。
 *
 * @details
 * 所有内置小部件（时钟、日历、系统监控、频谱、电池、待办、便签、天气）都继承本类，
 * 只需要覆写三个钩子：
 * - `paintContent()` —— 在给定内容矩形里画自己的内容；
 * - `applySettings()` —— 设置（归一化后）变化时重建自己的缓存；
 * - `contentSize()` —— 需要非默认长宽比时才覆写。
 *
 * 基类负责契约 [docs/widget-host.md] §6 的全部窗口约定：无边框 `Qt::Tool`、透明背景、
 * 不进任务栏与 Alt+Tab、置底（`HWND_BOTTOM`，激活后重新压回）、左键拖动、锁定后
 * 鼠标穿透（`WS_EX_TRANSPARENT` + `WA_TransparentForMouseEvents`）、缩放档位几何、
 * 皮肤配色与圆角。**不挂 WorkerW 桌面层**：Win+D 隐藏后由 dock 的 Alt+W 找回。
 *
 * @note
 * - 派生类的构造函数应当只做「建界面之外」的准备（成员初始化、绑定上下文），
 *   不要在构造函数里读文件或开定时器——重活放到 `applySettings()` 或第一次
 *   `paintContent()` 之后的事件里，否则构造失败会连累整个宿主。
 * - `paintEvent` 已在基类实现：先贴缓存的背景色与圆角，再调 `paintContent()`。
 *   **派生类不要再覆写 `paintEvent`**，否则会绕过背景与透明度口径。
 * - 卸载顺序（契约 §10.4）：宿主依次执行
 *   `WidgetWindow::dispose()`（内部调 `onDispose()`）→ `WidgetContextImpl::teardown()`
 *   （回收定时器与存储）→ 销毁窗口 → 销毁上下文。
 * - 上下文必须比窗口活得久：窗口在 `setContext()` 里订阅皮肤与设置变化，
 *   回调用 `QPointer` 弱引用窗口，因此上下文晚于窗口销毁也是安全的。
 *
 * @warning `paintContent()` 在绘制路径里每帧调用：禁止 IO、禁止创建 `QPixmap`/
 *          `QFontMetrics` 之类的大对象、禁止打日志（见契约 §6 的性能约束）。
 *          需要重活的钩子只有 `applySettings()` / `onSkinChanged()` / `onDispose()`。
 */

#pragma once

#include <QColor>
#include <QJsonObject>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QWidget>
#include <functional>

#include "render/Skin.hpp"
#include "widgets/host/WidgetTypes.hpp"

class QContextMenuEvent;
class QMenu;
class QMouseEvent;
class QPaintEvent;
class QPainter;
class QTimer;
class QShowEvent;

namespace my_dock::widgets
{
class WidgetContext;
class WidgetWindow;

/// 内容区相对窗口边缘的内边距（逻辑像素，scale = 100）：随缩放档位一起折算。
inline constexpr qint32 kWidgetContentPadding = 12;

/**
 * @brief 小部件窗口基类（内置小部件唯一的父类）。
 *
 * @details
 * 典型用法（宿主侧）：
 * @code
 * WidgetContextImpl context(options);
 * WidgetWindow* window = WidgetFactory::instance().create(type, &context);
 * if (window != nullptr) {
 *     window->setPositionChangedHandler([&store](const QPoint& pos) { ... });
 *     window->move(instance.pos);
 *     window->show();
 * }
 * @endcode
 *
 * 典型用法（小部件侧）：
 * @code
 * class ClockWidget final : public my_dock::widgets::WidgetWindow
 * {
 * public:
 *     explicit ClockWidget(WidgetContext* context) : WidgetWindow(nullptr) { setContext(context); }
 *
 * protected:
 *     void paintContent(QPainter& painter, const QRect& contentRect) override;
 *     void applySettings(const QJsonObject& settings) override;
 *     void onDispose() override;
 * };
 * @endcode
 */
class WidgetWindow : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief 构造一个还没有上下文的小部件窗口。
     * @param parent 可选的 QWidget 父对象；小部件窗口是顶层窗口，通常传 nullptr。
     * @note 构造函数只设置窗口标志与属性，不做 IO；上下文用 `setContext()` 注入。
     */
    explicit WidgetWindow(QWidget* parent = nullptr);

    ~WidgetWindow() override;

    // ---- 宿主注入（缺省值都可用，宿主按需覆盖） ----

    /**
     * @brief 绑定宿主上下文：类型、皮肤与设置立即同步，并订阅后续变化。
     * @param context 宿主上下文；传 nullptr 表示解绑（解绑后不再接收皮肤与设置通知）。
     * @note 必须在 `show()` 之前调用，否则首帧会按默认皮肤（无效色，透明）绘制。
     *       上下文必须比窗口活得久（见文件头）。
     */
    void setContext(WidgetContext* context);

    /// @brief 当前绑定的上下文；未绑定时返回 nullptr。
    WidgetContext* context() const;

    /// @brief 设置实例 id（宿主从 `widgets.json` 取出后注入，用于日志与存储映射）。
    void setInstanceId(const QString& instanceId);

    /// @brief 实例 id；未注入时为空串。
    QString instanceId() const;

    /**
     * @brief 显式指定小部件类型。
     * @param type 内置类型，决定默认尺寸与日志分类。
     * @note `setContext()` 会从上下文里取类型；调用本函数可以覆盖它（测试与特殊场景用）。
     */
    void setWidgetType(WidgetType type);

    /// @brief 当前小部件类型。
    WidgetType widgetType() const;

    /// @brief 记录窗口所在屏幕名（拖动或宿主布局后更新，用于 `widgets.json` 的 `screen`）。
    void setScreenName(const QString& screenName);

    /// @brief 当前记录的屏幕名。
    QString screenName() const;

    // ---- 几何 ----

    /**
     * @brief 设置缩放档位并按档位重设窗口尺寸。
     * @param percent 百分比；越界夹到 [50, 200]，并对齐到最近的 25 档位。
     * @note 几何 = `contentSize()`，基类实现按 `widgetTypeDefaultSize(type) × scale / 100`
     *       折算（四舍五入）。窗口左上角不变，避免放大时整窗跳到屏幕外。
     */
    void setScalePercent(qint32 percent);

    /// @brief 当前缩放档位（恒为 50–200 之间 25 的整数倍）。
    qint32 scalePercent() const;

    /**
     * @brief 内容区矩形（窗口坐标）：内边距之后、并扣掉统一标题栏与间距的区域。
     * @return 内容区；窗口过小时可能为空矩形。
     * @note `paintContent()` 收到的就是这个矩形，子部件不要自己再算内边距。
     */
    QRect contentRect() const;

    /**
     * @brief 标题栏矩形（已按缩放折算）。
     * @return 扣除内边距后，内容区上方的标题带。
     */
    /**
     * @brief 标题栏矩形（已按缩放折算）。
     * @return 扣除内边距后，内容区上方的标题带。
     */
    QRect headerRect() const;

    /**
     * @brief 小部件窗口尺寸：默认内容尺寸 + 统一标题栏占用的高度。
     * @param type 小部件类型。
     * @param scalePercent 缩放百分比。
     * @return 含标题栏的窗口尺寸。
     */
    static QSize widgetWindowSize(WidgetType type, qint32 scalePercent);

    /**
     * @brief 重算缓存的标题字体、标题文本与强调色（换肤 / 缩放 / 尺寸变化时调用）。
     */
    void updateTitleCache();

    /**
     * @brief 尺寸变化后重算标题省略文本。
     * @param event 尺寸事件。
     */
    void resizeEvent(QResizeEvent* event) override;

    // ---- 锁定 ----

    /**
     * @brief 设置锁定状态。
     * @param locked true 表示不可拖动且鼠标穿透。
     * @note 穿透是双重的：`WA_TransparentForMouseEvents` 让 Qt 不派发鼠标事件，
     *       `WS_EX_TRANSPARENT` 让 Windows 把点击交给下面的窗口。锁定后窗口收不到
     *       右键菜单，只能从 dock 的「小部件」菜单解除（契约 §6）。
     */
    void setLocked(bool locked);

    /// @brief 是否锁定。
    bool isLocked() const;

    // ---- 皮肤 ----

    /**
     * @brief 应用一套皮肤（宿主换肤或上下文通知时调用）。
     * @param skin 皮肤描述，按值保存。
     * @note 颜色在这里用 `render::blendedOpacity()` 折算好并缓存，`paintEvent` 只取缓存。
     *       折算口径与 `SkinPainter` 一致（颜色 Alpha × `opacity` / 100）。
     */
    void applySkin(const render::SkinSpec& skin);

    /// @brief 当前皮肤。
    const render::SkinSpec& skin() const;

    /// @brief 已折算的窗口背景色；皮肤没配颜色时是无效色（绘制时跳过）。
    QColor backgroundColor() const;

    /// @brief 已折算的边框色；皮肤没配颜色时是无效色。
    QColor borderColor() const;

    /// @brief 已折算的主文字色（子部件画文字时用它，保证透明度档位一致）。
    QColor textColor() const;

    /**
     * @brief 按当前皮肤透明度折算任意皮肤颜色。
     * @param color 皮肤里配置的颜色。
     * @return Alpha 折算后的颜色；无效色原样返回。
     * @note 子部件画自定义元素（进度条、高亮）时必须走这个函数，
     *       否则右键调透明度时会出现「面板变透、内容不变」的不一致。
     */
    QColor blendedColor(const QColor& color) const;

    /// @brief 当前皮肤的背景圆角半径（逻辑像素）。
    qint32 cornerRadius() const;

    // ---- 卸载 ----

    /**
     * @brief 卸载：调用一次 `onDispose()`（重复调用无副作用）。
     * @note 宿主必须**先**调它，再回收定时器/存储/网络，最后销毁窗口（契约 §10.4）。
     */
    void dispose();

    /// @brief 是否已经卸载。
    bool isDisposed() const;

    // ---- 宿主回写 ----

    /**
     * @brief 设置「位置变化」回调（拖动结束、宿主移动窗口后触发）。
     * @param handler 回调；传空函数对象取消。
     * @note 只关心最终位置：拖动过程中不回调，避免每帧落盘（契约 §6 的拖动性能要求）。
     *       宿主在这个回调里把新位置写回 `WidgetStore`。
     */
    void setPositionChangedHandler(std::function<void(const QPoint&)> handler);

    /**
     * @brief 把窗口压回 z 序最底层（`HWND_BOTTOM`），不激活、不改尺寸。
     * @note 窗口显示后与每次被激活后都会自动调用；宿主一般不需要手工调。
     */
    void pushToBottom();

    /**
     * @brief 临时浮到最前，`durationMs` 后自动落回最底层。
     * @param durationMs 停留时长（毫秒）；<= 0 时立即落回（等于只调一次 pushToBottom()）。
     * @note 「置底」是小部件的常态，但用户刚添加一个实例时如果它直接落在所有窗口
     *       后面，看起来就像"点了没反应"。这里只提升 z 序、不激活窗口，所以不会
     *       触发 `WindowActivate` 那条立即置底的路径。
     */
    void revealTemporarily(qint32 durationMs = 1500);

protected:
    /**
     * @brief 设置变化钩子（在绘制路径之外调用）。
     * @param settings 已归一化的设置对象（缺失补默认值、越界截断）。
     * @note 基类实现为空；派生类在这里解析自己的字段并重建缓存。默认实现之后
     *       基类会 `update()` 一次，因此派生类不必自己请求重绘。
     */
    virtual void applySettings(const QJsonObject& settings);

    /**
     * @brief 卸载钩子：派生类在这里 flush 存储、停掉外部数据源、断开信号。
     * @note 基类实现在这里不做回收（定时器与存储在 `WidgetContextImpl::teardown()` 里回收），
     *       派生类可以放心调 `context()->storage()->flush()`。
     */
    virtual void onDispose();

    /**
     * @brief 当前档位下内容区应有的尺寸。
     * @return 尺寸；基类按 `widgetTypeDefaultSize(type) × scalePercent / 100` 折算。
     * @note 覆写它可以声明非默认长宽比；基类用它的返回值作为窗口尺寸
     *       （`setScalePercent()` 之后才生效）。
     */
    virtual QSize contentSize() const;

    /**
     * @brief 皮肤变化钩子（在绘制路径之外调用）。
     * @param skin 新皮肤；基类已经把配色折算进缓存。
     * @note 派生类如果缓存了与皮肤相关的字体、图标或渐变，在这里重建。
     */
    virtual void onSkinChanged(const render::SkinSpec& skin);

    /**
     * @brief 单击钩子：在内容区内按下并原位松开（没有拖动窗口）时调用。
     * @param contentPos 相对内容区左上角的坐标（已扣掉内边距）。
     * @note 待办勾选、便签编辑、天气署名链接这类交互在这里做命中测试。
     *       **不要**覆写 `mousePressEvent` / `mouseReleaseEvent` 来处理单击：拖动窗口
     *       走的是那两个函数，覆写会打断拖动。右键与其它交互可以覆写
     *       `QWidget::contextMenuEvent` 等，但对左键要保留基类行为。
     */
    virtual void onClicked(const QPoint& contentPos);

    /**
     * @brief 绘制内容（每帧在绘制路径里调用）。
     * @param painter 已设置抗锯齿的画笔，坐标系是窗口坐标。
     * @param contentRect 内容区矩形（已扣掉内边距）。
     * @warning 禁止 IO、禁止创建大对象、禁止打日志；只能画已经准备好的缓存内容。
     */
    virtual void paintContent(QPainter& painter, const QRect& contentRect);

    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    bool event(QEvent* event) override;

    /**
     * @brief 右键菜单：所有小部件共用，当前只有「删除」一项。
     * @param event 右键事件；菜单在全局坐标处弹出。
     * @note 删除走 `WidgetContext::requestRemove()`，由宿主完成卸载与落盘；
     *       后续要加「设置 / 刷新间隔」等条目时在这一个菜单里加即可。
     */
    void contextMenuEvent(QContextMenuEvent* event) override;

protected:
    /**
     * @brief 构建右键菜单（与 contextMenuEvent 弹出的内容一致，但不 exec()）。
     * @return 新建的菜单（无父对象），调用方负责 delete。
     * @note 派生类可覆写以追加自己的菜单项；默认只有「删除」。
     */
    QMenu* createContextMenu();

#if defined(MYDOCK_TESTING)
public:
    /**
     * @brief 用例专用：构建右键菜单，供用例检查菜单项而不 exec()。
     * @return 新建的菜单（无父对象），调用方负责 delete。
     */
    QMenu* createContextMenuForTesting()
    {
        return createContextMenu();
    }

    /**
     * @brief 用例专用：菜单里是否已经选了「删除」但还没真正请求宿主。
     */
    bool removePendingForTesting() const
    {
        return m_removeRequested;
    }

    /**
     * @brief 用例专用：执行 exec() 返回后那段「把删除请求交给宿主」的逻辑。
     */
    void completePendingRemoveForTesting()
    {
        consumeRemoveRequest();
    }
#endif  // MYDOCK_TESTING

private:
    /**
     * @brief 用户在菜单里选了「删除」时，把请求交给宿主（在菜单关闭之后调用）。
     * @note 宿主会 dispose + deleteLater 本窗口，所以调用后不要再碰成员。
     */
    void consumeRemoveRequest();

    /// @brief 设置窗口标志与透明属性（构造函数里调用一次）。
    void initWindowFlags();

    /// @brief 按当前档位重设几何（`resize(contentSize())`）。
    void applyScaleGeometry();

    /// @brief 按锁定状态设置 / 清除 Qt 属性与 `WS_EX_TRANSPARENT`。
    void applyMouseTransparency();

    /// @brief 把皮肤颜色折算进缓存（`applySkin()` 里调用）。
    void updateCachedColors();

    /// @brief 结束一次拖动（`reportPosition` 为 false 时不回调位置处理器）。
    /// @param reportPosition true 表示真的移动过就把最终位置交还宿主；锁定 / 卸载时为 false。
    void finishDrag(bool reportPosition);

    WidgetContext* m_context{nullptr};     ///< 宿主上下文；生命周期长于本窗口
    QString m_instanceId;                  ///< 实例 id（`w-3f2a`）
    WidgetType m_type{WidgetType::Clock};  ///< 小部件类型，决定默认尺寸
    bool m_typeExplicit{false};            ///< 是否由 `setWidgetType()` 显式指定过
    QString m_screenName;                  ///< 最近一次记录的屏幕名
    qint32 m_scalePercent{100};            ///< 缩放档位（50–200，25 的整数倍）
    bool m_locked{false};                  ///< 锁定：不可拖动且鼠标穿透
    bool m_disposed{false};
    /// 临时浮起的回落定时器：反复调用时重排，不叠加多个回调
    QTimer* m_revealTimer{nullptr};
    /// 用户在上一次右键菜单里选了「删除」：exec() 返回后才真正请求宿主删除
    bool m_removeRequested{false};  ///< 是否已卸载
    bool m_dragging{false};         ///< 是否按下了左键（可能还没移动）
    bool m_dragMoved{false};        ///< 本次按下后是否真的移动过窗口
    bool m_mouseGrabbed{false};     ///< 是否已 grabMouse（拖动结束后要还回去）
    QPoint m_dragOffset;            ///< 按下时光标相对窗口左上角的偏移

    std::function<void(const QPoint&)> m_positionChangedHandler;  ///< 位置回写回调

    render::SkinSpec m_skin;    ///< 当前皮肤（值拷贝，换肤时整体替换）
    QColor m_backgroundColor;   ///< 已折算的背景色；无效色表示不画背景
    QColor m_borderColor;       ///< 已折算的边框色；无效色表示不画边框
    QColor m_textColor;         ///< 已折算的文字色
    QColor m_accentColor;       ///< 已折算的强调色（标题圆点）
    QFont m_titleFont;          ///< 缓存的标题字体（按缩放折算）
    QString m_titleText;        ///< 缓存的标题文本（按标题栏宽度省略）
    qint32 m_cornerRadius{18};  ///< 背景圆角半径（取自皮肤 metrics）
    qint32 m_borderWidth{1};    ///< 边框宽度（取自皮肤 metrics），0 表示不画
};
}  // namespace my_dock::widgets
