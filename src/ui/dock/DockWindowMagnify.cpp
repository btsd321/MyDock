/**
 * @file   DockWindowMagnify.cpp
 * @brief  Dock 悬停放大的逐帧几何：统一放大内核 → 窗口按增长变长 → 命中与命中矩形。
 *
 * @details
 * `DockWindow` 的实现按职责分在几个文件里（成员与实现依赖在 `DockWindow_p.hpp`）：
 * - `DockWindow.cpp`：生命周期、几何、设置应用、显隐状态迁移、右键菜单外壳与绘制入口；
 * - 本文件：悬停放大的逐帧几何 —— 组装 `dock::MagnifyInput`、跑 `computeMagnifyLayout`、
 *   按两端增长改窗口几何；条目矩形与命中映射见 `dock/MagnifyFrame.hpp`；
 * - 一帧的绘制在 `DockItemPainter`，悬停与预览条在 `DockHoverPreview`；
 * - 事件、几何重算、拖放、宿主接线与定时器分别在 `DockWindowEvents.cpp` /
 *   `DockWindowGeometry.cpp` / `DockWindowDrop.cpp` / `DockWindowHost.cpp` /
 *   `DockWindowInit.cpp`。
 *
 * 每帧流程（由 `MagnifyAnimator::updated()` 以约 5ms 节拍驱动）：
 * 1. 读弹簧强度 `amount`（0..1）→ `maxScale = 1 + (配置倍率 - 1) * amount`；
 * 2. 组装内核输入：逐条目宽度（分隔符窄、不参与放大）、间距、条内光标、两端 slack；
 * 3. `computeMagnifyLayout()` 得到逐项倍率 / 位移与两端增长；
 * 4. 静止矩形按 `leadingGrowth / trailingGrowth` 外扩成窗口矩形并 `setGeometry`；
 * 5. 按量化长度预热背景位图（绘制路径只做拉伸贴图），最后 `update()`。
 *
 * @note
 * - **不在这里预热图标**：图标档位按配置最大倍率预热一次即可，逐帧改几何只需
 *   `setGeometry` + 背景预热 + `update()`。
 * - **AppBar 与自动隐藏几何永远用静止矩形 `m_visibleRect`**：窗口逐帧变长时改工作区会
 *   把桌面图标一起挤动。
 * - 拖拽（内部排序 / 外部拖入）期间强度强制为 0：命中与绘制都回到静止布局，
 *   既有让位 / 插入位逻辑因此完全不受影响。
 */
#include <QList>
#include <QPoint>
#include <QRect>
#include <QSet>
#include <algorithm>
#include <cmath>

#include "dock/DockLayout.hpp"
#include "dock/MagnifyCursor.hpp"
#include "dock/MagnifyFrame.hpp"
#include "dock/MagnifyLayout.hpp"
#include "ui/dock/DockWindow.hpp"
#include "ui/dock/DockWindow_p.hpp"

namespace my_dock::ui
{
namespace
{
/// 放大倍率的硬上限：与 DockLayout 的条厚预留同一口径，设置写错也不能超出。
constexpr qreal kMaxMagnifyScale = dock::DockLayout::kMaxMagnifyScale;
}  // namespace

void DockWindow::rebuildMagnifyInput()
{
    if (!d->m_layoutMetricsValid)
    {
        return;
    }

    const qsizetype count = itemCount();
    const QSet<qsizetype> dividers = d->m_layout.dividerIndexes();
    d->m_magnifyInput.items.resize(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        // 分隔符只占一条细线的宽度，也不参与放大：缩放它只会把细线拉粗
        const bool divider = dividers.contains(index);
        const qint32 extent =
            divider ? d->m_layoutMetrics.dividerWidth : d->m_layoutMetrics.iconSize;
        d->m_magnifyInput.items[index].extent = static_cast<qreal>(extent);
        d->m_magnifyInput.items[index].canMagnify = !divider;
    }
    d->m_magnifyInput.spacing = static_cast<qreal>(d->m_layoutMetrics.spacing);
    // 基准尺寸取图标边长：分隔符比图标窄，交给内核「取最宽可放大条目」会把放大半径压小
    d->m_magnifyInput.referenceSize = static_cast<qreal>(d->m_layoutMetrics.iconSize);
}

qint32 DockWindow::quantizedBackgroundLength(qint32 length) const
{
    if (length <= 0)
    {
        return 0;
    }
    // 向上量化：缓存位图只会比窗口长一点，拉伸比例因此 < 1 + 步长 / 长度
    return ((length + kBackgroundQuantumPx - 1) / kBackgroundQuantumPx) * kBackgroundQuantumPx;
}

/**
 * @brief 按量化后的尺寸预热背景位图（绘制路径外调用）。
 *
 * @details
 * 每帧背景代价（内置皮肤、3–10 个图标、DPR 1.5、条长约 200–400 逻辑像素）：
 * - **不量化**（按精确尺寸预热）：每帧都要重新合成 —— 3 次 PNG 解码（小碎片，约
 *   0.15–0.4 ms）、一张约 300×101×1.5² ≈ 270 KB 画布的分配 + 填充 + 3 次平滑 drawImage
 *   + QPixmap 上传，合计约 0.5–1.0 ms；200fps 的放大动画里这是可观的单核占用，
 *   而且 32 条缓存会被几十个不同宽度迅速撑满、整表清空后再次合成。
 * - **量化**（当前实现）：每帧只有一次哈希查找（每 16px 才是一个新宽度，即每 2–4 帧
 *   合成一次）与一次拉伸 drawPixmap（约 0.05–0.1 ms），与静止时的背景贴图同量级。
 *
 * 拉伸比例 ≤ 16 / 条长（通常 < 5%），且只发生在主轴：交叉轴厚度与圆角半径不动。
 */
void DockWindow::warmBackgroundForFrame(const QRect& frameRect)
{
    if (frameRect.isEmpty())
    {
        return;
    }
    const bool horizontal = d->m_layout.orientation() == Qt::Horizontal;
    QRect warm = frameRect;
    if (horizontal)
    {
        warm.setWidth(quantizedBackgroundLength(frameRect.width()));
    }
    else
    {
        warm.setHeight(quantizedBackgroundLength(frameRect.height()));
    }
    // 位置不参与缓存键：只有尺寸、停靠边与 DPR 决定合成结果
    d->m_skinPainter.prewarmBackground(warm, dockEdge(), devicePixelRatioF());
}

/**
 * @brief 把弹簧光标换算成内核输入（含过冲夹取与「无光标」判定）。
 * @param count 条目数。
 * @param maxScale 本帧实际倍率（1.0 表示不放大）。
 */
void DockWindow::updateMagnifyCursorInput(qsizetype count, qreal maxScale)
{
    // 没有条目、强度为 0 或还没有指针位置时把光标置为「无」：内核会直接返回全 1、零增长。
    // 指针位置未知（刚构造 / 还没收到 move 或 enter）时拿默认的 0 会让条首图标莫名放大一帧；
    // 而**离开窗口时不清指针**：amount 弹簧还要靠它把缩放平滑收到 0，清掉会变成一帧瞬跳
    const qreal springCursor = d->m_magnify.cursor();
    const bool hasCursor =
        count > 0 && maxScale > 1.0 && d->m_magnifyPointerValid && std::isfinite(springCursor);
    // 弹簧的 0.9 阻尼会过冲：光标停在条首 / 左内边距附近、目标接近 0 时，值可能变成亚像素负值。
    // 内核把 `cursor < 0` 当「无光标」→ 整条塌回静止布局、下一帧再弹回（肉眼是闪缩）。
    // 所以喂进去之前必须把**值**也夹到条范围内，不能只夹目标
    d->m_magnifyInput.cursor =
        hasCursor ? std::clamp(springCursor, 0.0, dock::magnifyCursorSpan(d->m_layout, itemCount()))
                  : -1.0;
}

/**
 * @brief 计算静止条到屏幕可用区的主轴余量。
 * @param horizontal 是否水平排布。
 * @param rest 静止矩形。
 */
void DockWindow::updateMagnifySlack(bool horizontal, const QRect& rest)
{
    // slack = 静止条到屏幕可用区的余量（换算到主轴）。条通常居中，两侧都有余量；
    // dock 贴屏幕边缘时那一侧为 0，内核的处理是「增长全部导向另一侧」而不是禁止放大
    d->m_magnifyInput.slackLeading = 0.0;
    d->m_magnifyInput.slackTrailing = 0.0;
    if (!rest.isEmpty() && !d->m_screenArea.isEmpty())
    {
        if (horizontal)
        {
            d->m_magnifyInput.slackLeading =
                std::max(0.0, static_cast<qreal>(rest.left() - d->m_screenArea.left()));
            d->m_magnifyInput.slackTrailing = std::max(
                0.0,
                static_cast<qreal>(d->m_screenArea.right() + 1 - (rest.left() + rest.width())));
        }
        else
        {
            d->m_magnifyInput.slackLeading =
                std::max(0.0, static_cast<qreal>(rest.top() - d->m_screenArea.top()));
            d->m_magnifyInput.slackTrailing = std::max(
                0.0,
                static_cast<qreal>(d->m_screenArea.bottom() + 1 - (rest.top() + rest.height())));
        }
    }
}

/**
 * @brief 静止矩形按内核增长量扩张，并做兜底的屏幕夹取。
 * @param rest 静止矩形。
 * @param horizontal 是否水平排布。
 * @return 放大后的窗口矩形（已夹进可用区）。
 */
QRect DockWindow::magnifiedTargetRect(const QRect& rest, bool horizontal) const
{
    QRect target = rest;
    if (!rest.isEmpty())
    {
        // 静止长度就是 contentWidth(count)（窄屏时会先被 centeredBarRect 夹小，
        // 这里直接用静止矩形的主轴长度，窗口才与静止布局逐像素对得上）
        const qint32 leading = qRound(d->m_frameLayout.leadingGrowth);
        const qint32 trailing = qRound(d->m_frameLayout.trailingGrowth);
        if (horizontal)
        {
            target.setLeft(rest.left() - leading);
            target.setWidth(rest.width() + leading + trailing);
        }
        else
        {
            target.setTop(rest.top() - leading);
            target.setHeight(rest.height() + leading + trailing);
        }

        // 兜底夹取：内核已按 slack 压过增长，这里只处理「静止条本身比可用区还宽」等
        // 极端几何。只挪位置、不改尺寸——改尺寸会与内核给出的位移对不上，把尾部图标裁掉
        if (!d->m_screenArea.isEmpty())
        {
            if (horizontal && target.width() <= d->m_screenArea.width())
            {
                if (target.left() < d->m_screenArea.left())
                {
                    target.moveLeft(d->m_screenArea.left());
                }
                else if (target.right() > d->m_screenArea.right())
                {
                    target.moveLeft(d->m_screenArea.right() + 1 - target.width());
                }
            }
            else if (!horizontal && target.height() <= d->m_screenArea.height())
            {
                if (target.top() < d->m_screenArea.top())
                {
                    target.moveTop(d->m_screenArea.top());
                }
                else if (target.bottom() > d->m_screenArea.bottom())
                {
                    target.moveTop(d->m_screenArea.bottom() + 1 - target.height());
                }
            }
        }
    }
    return target;
}

void DockWindow::updateMagnifyFrame()
{
    if (!d->m_layoutMetricsValid)
    {
        return;
    }

    const qsizetype count = itemCount();
    if (d->m_magnifyInput.items.size() != count)
    {
        rebuildMagnifyInput();
    }

    const bool horizontal = d->m_layout.orientation() == Qt::Horizontal;
    const QRect rest = d->m_visibleRect;

    // 拖拽或位置动画期间强度强制为 0：
    // - 内部排序的落点与外部拖入的插入位都建立在静止矩形上，放大位移会让让位偏移翻倍；
    // - 滑入 / 滑出动画在改窗口位置，逐帧 setGeometry 会与它抢同一个属性，dock 会突然跳到位。
    const qreal amount = magnifyBlocked() ? 0.0 : std::clamp(d->m_magnify.amount(), 0.0, 1.0);
    const qreal configured = std::clamp(d->m_layoutMetrics.magnifyScale, 1.0, kMaxMagnifyScale);
    const qreal maxScale = 1.0 + (configured - 1.0) * amount;

    d->m_magnifyInput.maxScale = maxScale;
    // 2. 光标与余量：都换算成内核输入（负值 / 超出条范围会塌回静止布局）
    updateMagnifyCursorInput(count, maxScale);
    updateMagnifySlack(horizontal, rest);

    dock::computeMagnifyLayout(d->m_magnifyInput, d->m_frameLayout);

    // 滑入 / 滑出动画在改窗口位置：此时写 setGeometry 会与 QPropertyAnimation("pos")
    // 抢同一个属性，dock 会先跳到终点再被拉回。位置动画结束时由 resumeMagnify() 放行
    if (d->m_slide.state() == QAbstractAnimation::Running)
    {
        d->m_frameLeadingShift = 0;
        requestFrameRepaint();
        return;
    }

    // 3. 目标几何：按内核增长量扩张，再做兜底夹取
    const QRect target = magnifiedTargetRect(rest, horizontal);

    // 绘制与命中都按「窗口实际挪了多少」补正，而不是内核给的 leading：
    // 夹取之后两者可能差几像素，用错会让整排图标相对窗口偏一段
    d->m_frameLeadingShift = 0;
    if (!rest.isEmpty())
    {
        d->m_frameLeadingShift =
            horizontal ? (rest.left() - target.left()) : (rest.top() - target.top());
    }

    if (!d->m_visibility.isHidden() && !target.isEmpty() && target != geometry())
    {
        setGeometry(target);
        // 背景在绘制路径外预热：paintEvent 只做拉伸贴图，不合成位图、不读图
        warmBackgroundForFrame(target);
    }
    requestFrameRepaint();
}

void DockWindow::updateMagnifyCursor()
{
    // 指针有效性由窗口判断：dock 层的换算只认坐标，无法表达「还没收到过鼠标事件」
    if (!d->m_magnifyPointerValid)
    {
        d->m_magnify.setAmount(0.0);
        return;
    }
    const qreal value = dock::magnifyCursorValue(d->m_layout, itemCount(), d->m_visibleRect,
                                                 d->m_lastPointerGlobal);
    if (value < 0.0)
    {
        // 空 dock 或几何未就绪：把强度压到 0，动画器随即停表
        d->m_magnify.setAmount(0.0);
        return;
    }
    d->m_magnify.setCursor(value, 0.0, dock::magnifyCursorSpan(d->m_layout, itemCount()));
}

void DockWindow::freezeMagnify()
{
    // 立即归零而不是等弹簧衰减：拖拽的第一帧就必须按静止布局命中与绘制，
    // 列表菜单展开时锚点也必须取静止矩形
    d->m_magnify.snapTo(d->m_magnify.cursor(), 0.0);
    d->m_magnify.setAmount(0.0);
    updateMagnifyFrame();
}

void DockWindow::resumeMagnify()
{
    if (magnifyBlocked())
    {
        return;
    }
    // 交互结束后用户往往还停在原处，光标还在窗口上就重新拉满。
    // 用屏幕坐标现算而不是 underMouse()：系统拖放刚结束时它的值不可靠
    d->m_magnify.setAmount(cursorOverDock() ? 1.0 : 0.0);
    updateMagnifyFrame();
}

bool DockWindow::isDragGeometry() const
{
    return d->m_dragging || d->m_drop.externalDragActive();
}

bool DockWindow::magnifyBlocked() const
{
    // m_resumeMagnifyAfterDrop：外部拖入刚结束、让位偏移还在收回途中也算「禁止放大」，
    // 否则这期间一次鼠标移动就会把强度拉起来，与还没归零的 dropShift 叠成双倍位移；
    // m_folderMenu：列表菜单展开期间图标位置固定，指针移到别的图标上也不放大
    return isDragGeometry() || d->m_resumeMagnifyAfterDrop ||
           d->m_slide.state() == QAbstractAnimation::Running || d->m_folderMenu != nullptr;
}

}  // namespace my_dock::ui
