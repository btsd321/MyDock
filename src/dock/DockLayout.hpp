/**
 * @file   DockLayout.hpp
 * @brief  dock 条目的几何布局计算：纯数学，不依赖任何窗口或绘制对象。
 *
 * @details
 * 支持水平（底/顶）和垂直（左/右）两个方向。主轴为排列方向，交叉轴为厚度方向。
 * 坐标原点为 dock 窗口左上角；水平方向图标自左向右，垂直方向图标自上向下。
 *
 * @note
 * - 坐标与尺寸使用 qint32（QRect 的底层类型），下标与计数使用 qsizetype
 *   （与 QList::size() 一致），遵循编码规范 2.4 的基础类型约定。
 * - 所有数值均为 Qt 逻辑像素；Qt 6 会按屏幕 DPI 自动缩放，不要手工乘缩放因子。
 */
#pragma once

#include <QList>
#include <QPoint>
#include <QRect>
#include <QSet>
#include <QSize>
#include <Qt>
#include <QtGlobal>

namespace my_dock::dock
{
/// 窗口预览保活带的外扩像素：抵消光标在图标与预览条之间斜向移动、以及存续轮询
/// 间隔内产生的边界抖动。保活带只在「光标已经离开所有条目、正穿间隙」时生效，
/// 因此它是否伸进相邻图标格不影响悬停判定（见 DockWindow::updateHover）。
constexpr qint32 kPreviewKeepAlivePad = 4;

/// 预览条与触发图标之间的间隙（逻辑像素）：也是保活带必须连续盖住的那段距离。
constexpr qint32 kPreviewPanelGap = 6;

/// tooltip 锚点与 dock 条交叉轴外缘之间的间隙（逻辑像素）。
/// 锚点落在条外而不是图标外缘：条按最大放大预留了厚度，图标外缘在条内。
constexpr qint32 kToolTipGap = 8;

/**
 * @brief 计算窗口预览条的摆放矩形：放到 dock 外侧，并夹取到屏幕可用区。
 *
 * @param anchorGlobalRect 触发预览的图标矩形，**屏幕坐标**。
 * @param previewSize      预览条尺寸（逻辑像素，由槽数量决定）。
 * @param edge             dock 停靠边，决定预览条放在图标的哪一侧。
 * @param screenArea       锚点所在屏幕的**可用区域**（`QScreen::availableGeometry()`）；
 *                         传空矩形表示不做夹取。
 * @return 预览条矩形（屏幕坐标）；图标矩形或尺寸为空时返回空矩形。
 *
 * @details
 * 预览条必须落在 dock 的**外侧**（屏幕内侧），并且不能压住 dock：
 * - BottomEdge：图标上方（居中）；
 * - TopEdge：图标下方（居中），否则会整块跑出屏幕顶边；
 * - LeftEdge：图标右侧（垂直居中），否则会压在竖列里上方相邻的图标上；
 * - RightEdge：图标左侧（垂直居中）。
 * 非法的 edge 组合值按底边兜底，与 DockLayout 其它按边计算几何的函数一致。
 *
 * @note 预览条会接收鼠标：放在 dock 上会挡住相邻图标（既悬停不到也点不到），
 *       所以这里按边避让而不是一律放上方。
 * @note 结果会按 `screenArea` 夹取：预览条比可用区还大时贴住可用区左上角，
 *       至少保证左侧槽位可见、可以点。
 * @note 纯 QtCore/QtGui 几何，不依赖 Widgets，可无 GUI 单测。
 */
QRect previewPanelRect(const QRect& anchorGlobalRect, const QSize& previewSize, Qt::Edge edge,
                       const QRect& screenArea);

/**
 * @brief 计算窗口预览的保活带：覆盖「触发图标 → 间隙 → 预览条近边」的窄带。
 *
 * @param iconGlobalRect    触发预览的图标矩形，**屏幕坐标**。
 * @param previewGlobalRect 预览条窗口矩形，**屏幕坐标**（`QWidget::frameGeometry()`）。
 * @return 保活带矩形，屏幕坐标；两个输入都为空时返回空矩形。
 *
 * @details
 * 保活带 = 图标矩形 ∪ 间隙走廊，并沿两个方向外扩 kPreviewKeepAlivePad：
 * - 间隙方向（两矩形在哪一轴上分离，走廊就沿哪一轴）：从图标近边一直贯穿到预览条远边，
 *   保证「图标 → 间隙 → 预览条」是一条连续的可通行路径。左 / 右停靠时预览条在图标
 *   左右两侧，走廊因此是**横向**的：纵向只覆盖图标跨度 + padding，光标沿 dock 竖列
 *   上下移动会立刻离开保活带；
 * - 垂直于间隙的方向：只取图标在这一轴上的跨度 + 两侧 padding，**不随预览条变宽**
 *   （预览条比图标宽一个数量级，一个同时装下两者的矩形必然横向铺满整条 dock）。
 *
 * @note 保活带**故意不包含预览条整条宽度**：调用方判断「光标是否还该保留预览」时用
 *       「保活带 ∪ 预览条自身矩形」，见 DockWindow::cursorOverPreview()。
 * @note 保活带只在光标**已经离开所有条目**（正穿间隙）时参与判定：光标停在任何条目上
 *       都按该条目处理，否则图标间距调小时保活带会伸进相邻图标格，把旧预览粘住不放。
 * @note 两个矩形在两条轴上都分离（斜对角摆放）或都相交时没有单一直线走廊，
 *       退回两端的外接矩形；实际布局里预览条总贴着图标的那一侧，不会走到这两个分支。
 * @note 纯 QtCore/QtGui 几何，不依赖 Widgets，可无 GUI 单测。
 */
QRect previewKeepAliveZone(const QRect& iconGlobalRect, const QRect& previewGlobalRect);

/**
 * @brief 计算图标预热要覆盖的尺寸档位。
 * @param minSize  最小尺寸（未放大的图标边长）。
 * @param maxSize  最大尺寸（按配置倍率放大后的边长）。
 * @param maxSteps 档位上限；<=0 表示不预热。
 * @return 升序尺寸列表，首项为 minSize、末项为 maxSize；参数非法时返回空列表。
 * @note 档位够少时逐像素预热；跨度大时按 step = ceil(跨度 / maxSteps) 等步长抽样。
 *       未覆盖的中间尺寸会在首次悬停时各多一次解码并写入缓存，之后命中——
 *       不要为了省这几次解码把缓存按每个像素铺满（96px 图标要 97 档/条目）。
 */
QList<qint32> warmIconSizes(qint32 minSize, qint32 maxSize, qint32 maxSteps);

/**
 * @brief 把静止条目矩形变换成某一帧的视觉矩形：两轴按倍率缩放，主轴再按位移平移。
 *
 * @param restRect    静止（未放大）的条目矩形，**当前帧**的窗口坐标系。
 * @param scale       视觉倍率，>= 1；小于 1 按 1 处理（只放大不缩小），非正 / 非有限值返回空矩形。
 * @param offset      主轴中心相对静止中心的位移（逻辑像素，可为负）。
 * @param orientation 主轴方向：水平时缩放宽度、竖直时缩放高度。
 * @return 变换后的矩形；restRect 为空或 scale 非法时返回空矩形。
 *
 * @details
 * 两条轴都以静止中心为基准缩放，交叉轴中心因此保持不变（图标在条厚内居中）；
 * 主轴中心 = 静止中心 + offset。
 *
 * @note 尺寸按 `round(extent × scale)`、起点按「新中心 - 新尺寸的一半」取整：
 *       直接对 left/top 乘倍率会让偶数宽度向下取整，峰值整体偏半像素。
 * @note 倍率**只放大不缩小**：宿主误传 0..1 的权重时按 1 处理，不会把图标画得比静止还小。
 * @note 本函数只做几何，不含窗口增长：窗口按 `leadingGrowth` 变长后，调用方必须先把
 *       restRect 沿主轴平移同样的像素（`DockWindow::m_frameLeadingShift`），否则
 *       放大后的条目会相对窗口整体偏一段。
 * @note 纯 QtCore/QtGui 几何，不依赖 Widgets，可无 GUI 单测。
 */
QRect magnifiedItemRect(const QRect& restRect, qreal scale, qreal offset,
                        Qt::Orientation orientation);

/**
 * @brief 预览条里悬停槽的放大倍率上限。
 *
 * @details 与 dock 图标的 DockLayout::kMaxMagnifyScale 同量级但独立取值：
 * 缩略图槽是 200×120 的大块，放大到 1.25 已经足够突出，再大就会把整排槽推得太宽。
 * 曲线与挤压布局由统一内核 computeMagnifyLayout 计算，本常量只提供倍率上界。
 */
constexpr qreal kPreviewHoverScale = 1.25;

/**
 * @brief dock 条目布局计算器；支持水平与垂直两个方向。
 */
class DockLayout
{
public:
    /// 悬停放大的上限倍率（100% 增量 = 2.0 倍，与 core::kMaxMagnifyPercent 对齐）。
    /// dock 条厚度按它预留，见 contentHeight()。
    static constexpr qreal kMaxMagnifyScale = 2.0;

    /**
     * @brief 布局尺寸参数。
     */
    struct Metrics
    {
        qint32 iconSize{48};  ///< 图标边长
        qint32 spacing{12};   ///< 相邻图标的间距
        /// 分隔符在主轴上的占位宽度：它只是一条细线，不该占满一整个图标格
        qint32 dividerWidth{10};
        qint32 horizontalPadding{16};  ///< 主轴两端内边距（水平时为左右，垂直时为上下）
        qint32 verticalPadding{12};    ///< 交叉轴两端内边距（水平时为上下，垂直时为左右）
        /// 悬停放大上限倍率（1.0–kMaxMagnifyScale）：dock 条厚度按它预留，
        /// 放大到该倍率时图标四周仍各留一个 verticalPadding
        qreal magnifyScale{1.6};
    };

    /**
     * @brief 使用默认尺寸构造布局计算器（水平方向，48px 图标 / 12px 间距）。
     */
    DockLayout();

    /**
     * @brief 使用指定尺寸构造布局计算器。
     * @param metrics 尺寸参数。
     */
    explicit DockLayout(Metrics metrics);

    /**
     * @brief 由停靠边推导主轴方向。
     * @param edge 停靠边。
     * @return Qt::Horizontal 或 Qt::Vertical。
     */
    static Qt::Orientation orientationFor(Qt::Edge edge);

    /**
     * @brief 设置布局方向。
     * @param orientation 新方向。
     */
    void setOrientation(Qt::Orientation orientation);

    /**
     * @brief 获取当前布局方向。
     */
    Qt::Orientation orientation() const;

    /**
     * @brief 指定哪些下标是分隔符（它们只占 Metrics::dividerWidth 那么窄）。
     * @param indexes 分隔符下标集合；条目增删或拖动排序后必须重新下发，否则宽度会算错。
     * @note 默认空集合，此时所有条目按图标边长占位。
     */
    void setDividerIndexes(const QSet<qsizetype>& indexes);

    /**
     * @brief 当前分隔符下标集合。
     */
    const QSet<qsizetype>& dividerIndexes() const;

    /**
     * @brief 计算给定条目数量下的主轴方向长度。
     * @param count 条目数量，小于等于 0 时只返回两端留白。
     * @return 主轴长度，单位逻辑像素。
     * @note 只含主轴内边距，**不再为放大预留**：悬停放大时整条窗口按
     *       `leadingGrowth / trailingGrowth` 逐帧变长，静止长度再留一份就变成双倍预留，
     *       图标之间会多出两段永远用不到的空隙。
     */
    qint32 contentWidth(qsizetype count) const;

    /**
     * @brief 计算交叉轴方向厚度。
     * @return 放大后的图标边长（iconSize × magnifyScale 四舍五入）+ 两倍交叉轴内边距。
     * @note 厚度按最大放大预留：图标在条内居中，放大到配置倍率时四周仍各留一个
     *       verticalPadding。magnifyScale 为 1.0 时与「图标边长 + 2×内边距」完全一致。
     * @note 倍率先夹到 [1.0, kMaxMagnifyScale]：设置写错时条不会无限变厚。
     */
    qint32 contentHeight() const;

    /**
     * @brief 计算 dock 条整体尺寸（主轴长度 × 交叉轴厚度）。
     * @param count 条目数量。
     * @return 按当前方向排列的 QSize。
     */
    QSize contentSize(qsizetype count) const;

    /**
     * @brief 计算第 index 个图标的矩形。
     * @param index 条目下标，从 0 开始；越界时返回空矩形。
     * @param count 条目总数，用于边界校验。
     * @return 图标矩形，相对 dock 窗口左上角；交叉轴在条内居中。
     */
    QRect iconRect(qsizetype index, qsizetype count) const;

    /**
     * @brief 计算放大后的图标矩形：主轴与交叉轴都以未放大的图标为中心。
     * @param index      条目下标，从 0 开始。
     * @param count      条目总数，用于边界校验。
     * @param scaledSize 放大后的边长（正方形，逻辑像素）。
     * @return 放大后的图标矩形，相对 dock 窗口左上角；下标越界或 scaledSize 非正时返回空矩形。
     * @note 这是「在固定槽内放大」的旧几何，只用于不参与逐帧变换的场合（外部拖入的
     *       Folder 落点高亮）；悬停放大走 magnifiedItemRect() + 逐帧窗口增长。
     * @note dock 条厚度按最大放大预留（见 contentHeight()），放大后的图标在条内居中，
     *       因此任意倍率都不会顶穿 dock 条；与未放大时同心，悬停高亮不会跳动。
     */
    QRect scaledIconRect(qsizetype index, qsizetype count, qint32 scaledSize) const;

    /**
     * @brief 计算运行指示点矩形：交叉轴屏幕外侧、主轴居中。
     * @param iconRect 图标矩形；**悬停放大时必须传放大后的矩形**，否则圆点会画进图标里。
     * @param edge     停靠边，决定圆点画在哪一侧；非法组合值按底边兜底。
     * @param size     圆点直径。
     * @param offset   圆点中心到图标矩形外缘（贴屏幕外侧那条边）的距离。
     * @return 圆点矩形，相对 dock 窗口左上角；iconRect 为空或 size 非正时返回空矩形。
     * @note 位于交叉轴的屏幕外侧：底边在下、顶边在上、左边在左、右边在右，不遮挡图标。
     * @note 圆点跟着图标走（不贴条外缘）：条按最大放大预留的厚度落在图标外侧，
     *       圆点因此停在图标与条外缘之间的那段留白里。
     */
    QRect runDotRect(const QRect& iconRect, Qt::Edge edge, qint32 size, qint32 offset) const;

    /**
     * @brief 计算 tooltip 锚点：落在整条 dock 条的屏幕内侧之外。
     * @param iconRect 未放大的图标矩形（只取主轴中心）。
     * @param edge     停靠边，决定锚点在条外的哪一侧；非法组合值按底边兜底。
     * @param tipWidth 提示框的估算宽度（逻辑像素），只对右边生效；<=0 时按 0 处理。
     * @return 锚点坐标，相对 dock 窗口左上角；iconRect 为空时返回空坐标。
     *         调用方负责 mapToGlobal 转屏幕坐标。
     * @note 底边向上、顶边向下、左边向右、右边向左，与条外缘隔 kToolTipGap。
     * @note 锚点按条厚（contentHeight）算而不是按图标外缘：条按最大放大预留了厚度，
     *       图标外缘在条内，锚在那里提示框会压住图标本体。
     * @note 右边停靠时提示框会被系统夹回屏幕内、压住图标与光标（光标落到提示框上会让
     *       dock 反复收到 enter/leave 并重绘，实测导致掉帧），因此按 tipWidth 把锚点整体
     *       左移，让提示框停在 dock 左侧。
     */
    QPoint toolTipAnchor(const QRect& iconRect, Qt::Edge edge, qint32 tipWidth = 0) const;

    /**
     * @brief 计算窗口预览条的锚点矩形：主轴取图标跨度，交叉轴取整条 dock 条厚度。
     * @param index 条目下标，从 0 开始；越界时返回空矩形。
     * @param count 条目总数，用于边界校验。
     * @return 锚点矩形，相对 dock 窗口左上角。
     * @note 预览条摆在 dock 外侧，锚点交叉轴必须覆盖为放大预留的整条厚度：用未放大的
     *       图标矩形当锚点，预览条会压住放大后的图标顶部 / 底部。
     * @note 悬停放大时用重载版本传变换后的图标矩形，预览条才会跟着图标走。
     */
    QRect previewAnchorRect(qsizetype index, qsizetype count) const;

    /**
     * @brief 计算窗口预览条的锚点矩形：主轴取给定图标矩形，交叉轴取整条 dock 条厚度。
     * @param iconRect 图标矩形（**悬停放大时传变换后的矩形**），相对 dock 窗口左上角。
     * @return 锚点矩形；iconRect 为空时返回空矩形。
     */
    QRect previewAnchorRect(const QRect& iconRect) const;

    /**
     * @brief 取坐标在主轴方向上的分量。
     * @param position 相对 dock 窗口左上角的坐标。
     * @return 水平 dock 返回 x，竖直 dock 返回 y。
     * @note 供鼠标事件把光标坐标喂给 nearestIndex()，它按主轴取值。
     */
    qint32 mainAxis(const QPoint& position) const;

    /**
     * @brief 命中测试：判断坐标落在哪个图标上。
     * @param position 相对 dock 窗口左上角的坐标。
     * @param count 条目总数。
     * @return 图标下标；落在间距、内边距或条的放大留白上返回 -1。
     * @note 交叉轴只认图标本体那一段（图标在条内居中，上下留白不可命中）。
     * @note 这是**静止布局**的命中，拖放排序与外部拖入的落点判定必须继续用它：
     *       让位动画与插入位的语义都建立在静止矩形上。悬停 / 点击走
     *       indexAtMagnified()。
     */
    qsizetype indexAt(const QPoint& position, qsizetype count) const;

    /**
     * @brief 外部拖入的插入位：光标之前有多少个条目。
     * @param position 相对 dock 窗口左上角的坐标。
     * @param count 条目总数。
     * @return 0 表示插到最前，@p count 表示追加到末尾。
     * @note 用**未叠加让位偏移**的静止矩形：让位是观感，命中不能跟着一起动。
     * @note 纯几何，不依赖 Widgets，可无 GUI 单测。
     */
    qsizetype insertionIndexAt(const QPoint& position, qsizetype count) const;

    /**
     * @brief 命中测试：在**变换后**的条目矩形里找光标所在条目。
     * @param position  相对 dock 窗口左上角的坐标（当前帧的窗口坐标系）。
     * @param count     条目总数。
     * @param scales    逐条目视觉倍率；短于 count 时按 1.0。
     * @param offsets   逐条目主轴位移；短于 count 时按 0。
     * @param mainShift 本帧窗口相对静止矩形沿主轴移动的像素（窗口按增长变长时传正值）。
     * @return 条目下标；落在交叉轴留白或整条之外时返回 -1。
     *
     * @note 不能用静止矩形做命中：放大后视觉中心与尺寸都变了，静止矩形会把点击判给邻居，
     *       甚至判成「空」。
     * @note 光标落在两个**变换后**条目之间的间距里时，返回主轴中心最近的**可放大**条目：
     *       放大后条目间距仍然存在，但用户点的是看得见的图标，判给最近邻居比判成空白更符合直觉。
     *       分隔符（`setDividerIndexes()` 标记过的下标）**不参与**这个兜底：它只有一条细线那么宽，
     *       旁边间距里任意点都离它中心比离邻居图标近，按它兜底会让悬停间隙弹出分隔符的
     *       tooltip、按下直接变成拖分隔符。直接压在分隔符线本身仍然返回它（可以按住拖动）。
     *       整条两端之外（内边距区）仍返回 -1，保持「留白不可点」的既有语义。
     * @note 纯几何，不依赖 Widgets，可无 GUI 单测。
     */
    qsizetype indexAtMagnified(const QPoint& position, qsizetype count, const QList<qreal>& scales,
                               const QList<qreal>& offsets, qint32 mainShift = 0) const;

    /**
     * @brief 计算 dock 条在指定屏幕可用区中的居中矩形。
     * @param screenArea  目标屏幕的可用区域（已排除任务栏）。
     * @param barLength   期望的 dock 条主轴长度。
     * @param barThickness dock 条交叉轴厚度。
     * @param margin      与屏幕边缘的最小留白。
     * @param edge        停靠边（决定锚点和方向）；默认 BottomEdge。
     * @return 居中并贴边的矩形；主轴过短时压缩到至少 1px。
     * @note 用于多屏：不同屏幕的可用区可能不同，几何计算必须按传入区域独立进行。
     */
    static QRect centeredBarRect(const QRect& screenArea, qint32 barLength, qint32 barThickness,
                                 qint32 margin, Qt::Edge edge = Qt::BottomEdge);

    /**
     * @brief 找到主轴坐标最近的图标下标，用于拖拽排序的落点判定。
     * @param mainPos 光标在 dock 坐标系中的主轴坐标（水平时为 x，垂直时为 y）。
     * @param count   条目数量。
     * @return 最近的图标下标（0..count-1）；count 为 0 时返回 -1。
     * @note 按静止矩形算：拖拽排序期间放大强度被压到 0，视觉与落点都回到静止布局。
     */
    qsizetype nearestIndex(qint32 mainPos, qsizetype count) const;

    /**
     * @brief 计算「把 from 拖到 to」之后，每个条目沿主轴的目标位移。
     * @param count 条目总数（与 iconRect 的 count 一致）。
     * @param from 被拖动条目的原下标。
     * @param to 目标下标。
     * @return 与 count 等长的位移列表；被拖动条目本身为 0（它跟随光标）。
     * @note 用「重排后的版面 - 当前版面」求差，因此图标与分隔符宽度不同也能落在正确位置。
     */
    QList<qreal> dragReorderMainOffsets(qsizetype count, qsizetype from, qsizetype to) const;

    /**
     * @brief 获取当前图标边长。
     * @return 图标边长，单位逻辑像素。
     */
    qint32 iconSize() const;

private:
    /**
     * @brief 第 index 个条目在主轴上的占位宽度。
     * @param index 条目下标。
     * @return 分隔符返回 Metrics::dividerWidth，其余返回 iconSize。
     */
    qint32 itemWidthAt(qsizetype index) const;

    /**
     * @brief 第 index 个条目在主轴上的起点（相对 dock 窗口）。
     * @param index 条目下标。
     * @return 主轴坐标；已含主轴内边距与前面的间距。
     * @note 不含放大预留：悬停放大由窗口逐帧变长承担，静止布局不再留白。
     */
    qint32 itemOffsetAt(qsizetype index) const;

    Metrics m_metrics;                              ///< 布局尺寸参数副本
    Qt::Orientation m_orientation{Qt::Horizontal};  ///< 当前排列方向
    QSet<qsizetype> m_dividers;                     ///< 分隔符下标（这些条目只占很窄的宽度）
};
/**
 * @brief 把 from 拖到 to 后，原下标 index 的新下标。
 * @param index 原下标。
 * @param from 被拖动条目的原下标。
 * @param to 目标下标。
 * @return 重排后的下标：被拖条目返回 to，区间内条目顺移一格，区间外原样返回。
 * @note 拖动预览里被拖条目要跟光标，计算位移时应跳过它（它自己的偏移恒为 0）。
 */
qsizetype dragMovedIndex(qsizetype index, qsizetype from, qsizetype to);
}  // namespace my_dock::dock
