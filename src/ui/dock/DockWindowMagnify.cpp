/**
 * @file   DockWindowMagnify.cpp
 * @brief  Dock 悬停放大的逐帧几何：统一放大内核 → 窗口按增长变长 → 命中与命中矩形。
 *
 * @details
 * `DockWindow` 的成员函数按职责拆成多个编译单元（单文件 600 行上限，见 docs/cpp-typle.md）：
 * - `DockWindow.cpp`：生命周期、几何、鼠标与隐藏动画（窗口本体）；
 * - 本文件：悬停放大的逐帧几何 —— 组装 `dock::MagnifyInput`、跑 `computeMagnifyLayout`、
 *   按两端增长改窗口几何、给绘制 / 命中提供变换后的条目矩形；
 * - `DockWindowPaint.cpp`：`applySkin()`、`paintEvent()`、`drawItem()` 与 `warmIconCache()`；
 * - `DockWindowDrop.cpp` / `DockWindowMenu.cpp` / `DockWindowSystem.cpp` / `DockWindowHost.cpp`。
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
#include "dock/MagnifyLayout.hpp"
#include "ui/dock/DockWindow.hpp"

namespace my_dock::ui
{
namespace
{
/// 放大倍率的硬上限：与 DockLayout 的条厚预留同一口径，设置写错也不能超出。
constexpr qreal kMaxMagnifyScale = dock::DockLayout::kMaxMagnifyScale;
}  // namespace

void DockWindow::rebuildMagnifyInput()
{
    if (!m_layoutMetricsValid)
    {
        return;
    }

    const qsizetype count = itemCount();
    const QSet<qsizetype> dividers = m_layout.dividerIndexes();
    m_magnifyInput.items.resize(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        // 分隔符只占一条细线的宽度，也不参与放大：缩放它只会把细线拉粗
        const bool divider = dividers.contains(index);
        const qint32 extent = divider ? m_layoutMetrics.dividerWidth : m_layoutMetrics.iconSize;
        m_magnifyInput.items[index].extent = static_cast<qreal>(extent);
        m_magnifyInput.items[index].canMagnify = !divider;
    }
    m_magnifyInput.spacing = static_cast<qreal>(m_layoutMetrics.spacing);
    // 基准尺寸取图标边长：分隔符比图标窄，交给内核「取最宽可放大条目」会把放大半径压小
    m_magnifyInput.referenceSize = static_cast<qreal>(m_layoutMetrics.iconSize);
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
    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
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
    m_skinPainter.prewarmBackground(warm, dockEdge(), devicePixelRatioF());
}

void DockWindow::updateMagnifyFrame()
{
    if (!m_layoutMetricsValid)
    {
        return;
    }

    const qsizetype count = itemCount();
    if (m_magnifyInput.items.size() != count)
    {
        rebuildMagnifyInput();
    }

    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
    const QRect rest = m_visibleRect;

    // 拖拽或位置动画期间强度强制为 0：
    // - 内部排序的落点与外部拖入的插入位都建立在静止矩形上，放大位移会让让位偏移翻倍；
    // - 滑入 / 滑出动画在改窗口位置，逐帧 setGeometry 会与它抢同一个属性，dock 会突然跳到位。
    const qreal amount = magnifyBlocked() ? 0.0 : std::clamp(m_magnify.amount(), 0.0, 1.0);
    const qreal configured = std::clamp(m_layoutMetrics.magnifyScale, 1.0, kMaxMagnifyScale);
    const qreal maxScale = 1.0 + (configured - 1.0) * amount;

    m_magnifyInput.maxScale = maxScale;
    // 没有条目、强度为 0 或还没有指针位置时把光标置为「无」：内核会直接返回全 1、零增长。
    // 指针位置未知（刚构造 / 还没收到 move 或 enter）时拿默认的 0 会让条首图标莫名放大一帧；
    // 而**离开窗口时不清指针**：amount 弹簧还要靠它把缩放平滑收到 0，清掉会变成一帧瞬跳
    const qreal springCursor = m_magnify.cursor();
    const bool hasCursor =
        count > 0 && maxScale > 1.0 && m_magnifyPointerValid && std::isfinite(springCursor);
    // 弹簧的 0.9 阻尼会过冲：光标停在条首 / 左内边距附近、目标接近 0 时，值可能变成亚像素负值。
    // 内核把 `cursor < 0` 当「无光标」→ 整条塌回静止布局、下一帧再弹回（肉眼是闪缩）。
    // 所以喂进去之前必须把**值**也夹到条范围内，不能只夹目标
    m_magnifyInput.cursor = hasCursor ? std::clamp(springCursor, 0.0, magnifyCursorSpan()) : -1.0;

    // slack = 静止条到屏幕可用区的余量（换算到主轴）。条通常居中，两侧都有余量；
    // dock 贴屏幕边缘时那一侧为 0，内核的处理是「增长全部导向另一侧」而不是禁止放大
    m_magnifyInput.slackLeading = 0.0;
    m_magnifyInput.slackTrailing = 0.0;
    if (!rest.isEmpty() && !m_screenArea.isEmpty())
    {
        if (horizontal)
        {
            m_magnifyInput.slackLeading =
                std::max(0.0, static_cast<qreal>(rest.left() - m_screenArea.left()));
            m_magnifyInput.slackTrailing = std::max(
                0.0, static_cast<qreal>(m_screenArea.right() + 1 - (rest.left() + rest.width())));
        }
        else
        {
            m_magnifyInput.slackLeading =
                std::max(0.0, static_cast<qreal>(rest.top() - m_screenArea.top()));
            m_magnifyInput.slackTrailing = std::max(
                0.0, static_cast<qreal>(m_screenArea.bottom() + 1 - (rest.top() + rest.height())));
        }
    }

    dock::computeMagnifyLayout(m_magnifyInput, m_frameLayout);

    // 滑入 / 滑出动画在改窗口位置：此时写 setGeometry 会与 QPropertyAnimation("pos")
    // 抢同一个属性，dock 会先跳到终点再被拉回。位置动画结束时由 resumeMagnify() 放行
    if (m_slide.state() == QAbstractAnimation::Running)
    {
        m_frameLeadingShift = 0;
        requestFrameRepaint();
        return;
    }

    QRect target = rest;
    if (!rest.isEmpty())
    {
        // 静止长度就是 contentWidth(count)（窄屏时会先被 centeredBarRect 夹小，
        // 这里直接用静止矩形的主轴长度，窗口才与静止布局逐像素对得上）
        const qint32 leading = qRound(m_frameLayout.leadingGrowth);
        const qint32 trailing = qRound(m_frameLayout.trailingGrowth);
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
        if (!m_screenArea.isEmpty())
        {
            if (horizontal && target.width() <= m_screenArea.width())
            {
                if (target.left() < m_screenArea.left())
                {
                    target.moveLeft(m_screenArea.left());
                }
                else if (target.right() > m_screenArea.right())
                {
                    target.moveLeft(m_screenArea.right() + 1 - target.width());
                }
            }
            else if (!horizontal && target.height() <= m_screenArea.height())
            {
                if (target.top() < m_screenArea.top())
                {
                    target.moveTop(m_screenArea.top());
                }
                else if (target.bottom() > m_screenArea.bottom())
                {
                    target.moveTop(m_screenArea.bottom() + 1 - target.height());
                }
            }
        }
    }

    // 绘制与命中都按「窗口实际挪了多少」补正，而不是内核给的 leading：
    // 夹取之后两者可能差几像素，用错会让整排图标相对窗口偏一段
    m_frameLeadingShift = 0;
    if (!rest.isEmpty())
    {
        m_frameLeadingShift =
            horizontal ? (rest.left() - target.left()) : (rest.top() - target.top());
    }

    if (!m_visibility.isHidden() && !target.isEmpty() && target != geometry())
    {
        setGeometry(target);
        // 背景在绘制路径外预热：paintEvent 只做拉伸贴图，不合成位图、不读图
        warmBackgroundForFrame(target);
    }
    requestFrameRepaint();
}

qreal DockWindow::magnifyCursorValue() const
{
    const qsizetype count = itemCount();
    if (count <= 0 || !m_magnifyPointerValid || m_visibleRect.isEmpty())
    {
        return -1.0;
    }

    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
    const QRect first = m_layout.iconRect(0, count);
    const qreal firstStart =
        horizontal ? static_cast<qreal>(first.x()) : static_cast<qreal>(first.y());
    // 指针与静止矩形都用**屏幕坐标**：窗口悬停变长后局部坐标会整体漂移
    // m_frameLeadingShift，用局部坐标反推会让峰值偏一个 leading，并与绘制 / 命中
    // （都按变换后的矩形算）对不上。静止矩形不受窗口增长影响，这条路径没有反馈
    const qreal pointerMain = static_cast<qreal>(m_layout.mainAxis(m_lastPointerGlobal));
    const qreal restMain = static_cast<qreal>(m_layout.mainAxis(m_visibleRect.topLeft()));
    const qreal span = magnifyCursorSpan();
    // 与 setCursor 的夹取同一口径：扫出条外时峰值停在最近的一端，不会突然消失
    return std::clamp(pointerMain - restMain - firstStart, 0.0, span);
}

qreal DockWindow::magnifyCursorSpan() const
{
    const qsizetype count = itemCount();
    if (count <= 0)
    {
        return 0.0;
    }
    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
    const QRect first = m_layout.iconRect(0, count);
    const QRect last = m_layout.iconRect(count - 1, count);
    const qreal start = horizontal ? static_cast<qreal>(first.x()) : static_cast<qreal>(first.y());
    const qreal end = horizontal ? static_cast<qreal>(last.x() + last.width())
                                 : static_cast<qreal>(last.y() + last.height());
    return std::max<qreal>(0.0, end - start);
}

void DockWindow::updateMagnifyCursor()
{
    const qreal value = magnifyCursorValue();
    if (value < 0.0)
    {
        // 空 dock 或光标未知：把强度压到 0，动画器随即停表
        m_magnify.setAmount(0.0);
        return;
    }
    m_magnify.setCursor(value, 0.0, magnifyCursorSpan());
}

void DockWindow::suppressMagnifyForDrag()
{
    // 立即归零而不是等弹簧衰减：拖拽的第一帧就必须按静止布局命中与绘制
    m_magnify.snapTo(m_magnify.cursor(), 0.0);
    m_magnify.setAmount(0.0);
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
    m_magnify.setAmount(cursorOverDock() ? 1.0 : 0.0);
    updateMagnifyFrame();
}

bool DockWindow::magnifyBlocked() const
{
    // m_resumeMagnifyAfterDrop：外部拖入刚结束、让位偏移还在收回途中也算「禁止放大」，
    // 否则这期间一次鼠标移动就会把强度拉起来，与还没归零的 dropShift 叠成双倍位移
    return m_dragging || m_drop.externalDragActive() || m_resumeMagnifyAfterDrop ||
           m_slide.state() == QAbstractAnimation::Running;
}

QRect DockWindow::frameItemRect(qsizetype index) const
{
    const qsizetype count = itemCount();
    QRect rest = m_layout.iconRect(index, count);
    if (rest.isEmpty())
    {
        return {};
    }

    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
    if (m_frameLeadingShift != 0)
    {
        rest.translate(horizontal ? QPoint(m_frameLeadingShift, 0)
                                  : QPoint(0, m_frameLeadingShift));
    }
    const qreal scale = m_frameLayout.scales.value(index, 1.0);
    const qreal offset = m_frameLayout.offsets.value(index, 0.0);
    return dock::magnifiedItemRect(rest, scale, offset, m_layout.orientation());
}

qsizetype DockWindow::hitIndexAt(const QPoint& localPosition) const
{
    const qsizetype count = itemCount();
    if (count <= 0)
    {
        return -1;
    }
    if (m_dragging || m_drop.externalDragActive())
    {
        // 拖拽期间放大强度为 0：命中必须回到静止布局，与让位 / 插入位的几何同源
        return m_layout.indexAt(localPosition, count);
    }
    return m_layout.indexAtMagnified(localPosition, count, m_frameLayout.scales,
                                     m_frameLayout.offsets, m_frameLeadingShift);
}

#ifdef MYDOCK_TESTING
QRect DockWindow::frameItemRectForTesting(qsizetype index) const
{
    return frameItemRect(index);
}

qsizetype DockWindow::hitIndexForTesting(const QPoint& localPosition) const
{
    return hitIndexAt(localPosition);
}

qreal DockWindow::frameLeadingGrowthForTesting() const
{
    return m_frameLayout.leadingGrowth;
}

qreal DockWindow::frameTrailingGrowthForTesting() const
{
    return m_frameLayout.trailingGrowth;
}

void DockWindow::forceMagnifyCursorForTesting(qreal cursor)
{
    // 冻结定时器后直接写弹簧状态：模拟「指针有效、但光标弹簧过冲到负值」的那一帧，
    // 再走生产用的 updateMagnifyFrame()，用来断言喂给内核的光标已被夹回条范围
    m_magnifyPointerValid = true;
    m_magnify.setActive(false);
    m_magnify.snapTo(cursor, 1.0);
    updateMagnifyFrame();
}
#endif
}  // namespace my_dock::ui
