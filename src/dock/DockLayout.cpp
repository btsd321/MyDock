/**
 * @file   DockLayout.cpp
 * @brief  dock 条目布局计算的实现。
 *
 * @details
 * 主轴（水平 dock 为 x，竖直 dock 为 y）：主坐标 = 主轴内边距 + index * (图标边长 + 间距)；
 * 交叉轴：图标在条内居中，条厚按最大放大倍率预留（见 contentHeight()）。命中测试按同一公式
 * 反推下标，再校验点是否落在图标的方形区域内，避免把间距与内边距算作可点击区。
 * 主轴**不再**为放大预留：悬停时整条窗口按放大内核给出的两端增长逐帧变长，
 * 静止长度再留一份就成了双倍预留。
 * 悬停放大的逐帧几何由 magnifiedItemRect() 变换（缩放 + 平移），命中用
 * indexAtMagnified()；运行指示点、tooltip 与预览锚点都吃变换后的矩形。
 *
 * @note 该文件不涉及任何绘制与窗口对象，便于单元测试与后续动画复用。
 */
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>

#include "dock/DockLayout.hpp"

namespace my_dock::dock
{
namespace
{
/// 条目下标的有效区间为 [0, count)，负数用于表示未命中。
constexpr qsizetype kNoIndex = -1;
/// 圆周率，避免依赖平台的 M_PI 宏。
constexpr qreal kPi = 3.14159265358979323846;

/**
 * @brief 把配置的放大倍率夹到 [1.0, kMaxMagnifyScale]。
 * @param scale 配置的放大倍率。
 * @return 实际生效的放大倍率。
 * @note 条厚度、放大权重与图标预热必须同一口径：设置写错（越界）或皮肤内边距异常时
 *       都不能让图标顶穿 dock 条。
 */
qreal effectiveMagnifyScale(qreal scale)
{
    return std::max(1.0, std::min(scale, DockLayout::kMaxMagnifyScale));
}
}  // namespace

DockLayout::DockLayout() : DockLayout(Metrics{})
{
}

DockLayout::DockLayout(Metrics metrics) : m_metrics(metrics)
{
}

Qt::Orientation DockLayout::orientationFor(Qt::Edge edge)
{
    // 左右停靠竖排，其余（含非法的组合值）按横排处理，与底边兜底一致
    return (edge == Qt::LeftEdge || edge == Qt::RightEdge) ? Qt::Vertical : Qt::Horizontal;
}

void DockLayout::setOrientation(Qt::Orientation orientation)
{
    m_orientation = orientation;
}

Qt::Orientation DockLayout::orientation() const
{
    return m_orientation;
}

void DockLayout::setDividerIndexes(const QSet<qsizetype>& indexes)
{
    m_dividers = indexes;
}

const QSet<qsizetype>& DockLayout::dividerIndexes() const
{
    return m_dividers;
}

qint32 DockLayout::itemWidthAt(qsizetype index) const
{
    return m_dividers.contains(index) ? m_metrics.dividerWidth : m_metrics.iconSize;
}

qint32 DockLayout::itemOffsetAt(qsizetype index) const
{
    // 只有主轴内边距：放大不再占静止布局的留白，窗口按增长逐帧变长（见 contentWidth）
    qint32 offset = m_metrics.horizontalPadding;
    for (qsizetype current = 0; current < index; ++current)
    {
        offset += itemWidthAt(current) + m_metrics.spacing;
    }
    return offset;
}

qint32 DockLayout::contentWidth(qsizetype count) const
{
    // 主轴两端只有内边距：悬停放大时窗口按 leadingGrowth / trailingGrowth 变长，
    // 这里再预留一份就会双倍留白（图标之间多出两段用不到的空隙）
    const qint32 edge = m_metrics.horizontalPadding;
    if (count <= 0)
    {
        return 2 * edge;
    }
    // 逐项宽度求和（分隔符比图标窄），再加 (n-1) 段间距与两端留白
    qint32 items = 0;
    for (qsizetype index = 0; index < count; ++index)
    {
        items += itemWidthAt(index);
    }
    const qint32 gaps = static_cast<qint32>(count - 1) * m_metrics.spacing;
    return 2 * edge + items + gaps;
}

qint32 DockLayout::contentHeight() const
{
    // 厚度按最大放大预留：放大到配置倍率时图标仍完整落在条内
    const qreal scaledIcon =
        static_cast<qreal>(m_metrics.iconSize) * effectiveMagnifyScale(m_metrics.magnifyScale);
    return qRound(scaledIcon) + 2 * m_metrics.verticalPadding;
}

QSize DockLayout::contentSize(qsizetype count) const
{
    const qint32 length = contentWidth(count);
    const qint32 thickness = contentHeight();
    return m_orientation == Qt::Horizontal ? QSize(length, thickness) : QSize(thickness, length);
}

QRect DockLayout::iconRect(qsizetype index, qsizetype count) const
{
    if (index < 0 || index >= count)
    {
        return {};
    }

    const qint32 main = itemOffsetAt(index);
    const qint32 width = itemWidthAt(index);
    // 图标在条内居中：条厚按最大放大预留，未放大时上下（左右）留出对称的余量
    const qint32 cross = (contentHeight() - m_metrics.iconSize) / 2;
    // 交叉轴仍然按图标边长给高度：分隔符画在格子中间，看起来才是「一条细线」
    if (m_orientation == Qt::Horizontal)
    {
        return {main, cross, width, m_metrics.iconSize};
    }
    return {cross, main, m_metrics.iconSize, width};
}

QRect DockLayout::scaledIconRect(qsizetype index, qsizetype count, qint32 scaledSize) const
{
    const QRect base = iconRect(index, count);
    if (base.isEmpty() || scaledSize <= 0)
    {
        return {};
    }

    const bool horizontal = m_orientation == Qt::Horizontal;

    // 主轴方向始终居中：用起点 + 边长半值取中心（与 magnifiedItemRect 同一取整口径），
    // 再按放大后的边长反推起点，避免 QRect::center() 对偶数边长的半像素偏移
    const qreal mainCenter =
        horizontal ? static_cast<qreal>(base.x()) + static_cast<qreal>(base.width()) / 2.0
                   : static_cast<qreal>(base.y()) + static_cast<qreal>(base.height()) / 2.0;
    const qint32 mainStart = qRound(mainCenter - static_cast<qreal>(scaledSize) / 2.0);

    // 交叉轴同样在条内居中：条厚已按最大放大预留，居中后任意倍率都留在条内，
    // 且与未放大的图标同心，悬停高亮不会因为放大而向一侧跳动
    const qint32 crossStart = (contentHeight() - scaledSize) / 2;

    return horizontal ? QRect(mainStart, crossStart, scaledSize, scaledSize)
                      : QRect(crossStart, mainStart, scaledSize, scaledSize);
}

QRect DockLayout::runDotRect(const QRect& iconRect, Qt::Edge edge, qint32 size, qint32 offset) const
{
    if (iconRect.isEmpty() || size <= 0)
    {
        return {};
    }

    const QPoint center = iconRect.center();
    const qint32 half = size / 2;
    switch (edge)
    {
        case Qt::TopEdge:
            return QRect(center.x() - half, iconRect.top() - offset - half, size, size);
        case Qt::LeftEdge:
            return QRect(iconRect.left() - offset - half, center.y() - half, size, size);
        case Qt::RightEdge:
            return QRect(iconRect.right() + offset - half, center.y() - half, size, size);
        case Qt::BottomEdge:
        default:
            // 底边及其兜底：圆点中心在图标下沿之外 offset 处，落在交叉轴内边距里
            return QRect(center.x() - half, iconRect.bottom() + offset - half, size, size);
    }
}

QPoint DockLayout::toolTipAnchor(const QRect& iconRect, Qt::Edge edge, qint32 tipWidth) const
{
    if (iconRect.isEmpty())
    {
        return {};
    }

    // 锚点按条厚而不是图标外缘算：条按最大放大预留了厚度，图标外缘在条内，
    // 锚在那里提示框会压住图标本体
    const QPoint center = iconRect.center();
    const qint32 outside = contentHeight() + kToolTipGap;
    switch (edge)
    {
        case Qt::TopEdge:
            // 顶边：锚点在条的下方，主轴取图标中心
            return QPoint(center.x(), outside);
        case Qt::LeftEdge:
            // 左边：锚点在条的右侧，主轴取图标中心
            return QPoint(outside, center.y());
        case Qt::RightEdge:
            // 右边：锚点在条的左侧「一个提示框宽度 + 间隙」。提示框只能从锚点
            // 向右下展开，贴着屏幕右边缘会被夹回屏幕内并盖住图标与光标
            return QPoint(-kToolTipGap - qMax<qint32>(0, tipWidth), center.y());
        case Qt::BottomEdge:
        default:
            // 底边及其兜底：锚点在条的上方
            return QPoint(center.x(), -kToolTipGap);
    }
}

QRect DockLayout::previewAnchorRect(qsizetype index, qsizetype count) const
{
    return previewAnchorRect(iconRect(index, count));
}

QRect DockLayout::previewAnchorRect(const QRect& iconRect) const
{
    if (iconRect.isEmpty())
    {
        return {};
    }

    // 交叉轴取整条厚度（含为放大预留的留白），主轴只取图标跨度：预览条按这个矩形
    // 摆到 dock 外侧，放大后的图标也不会被它压住
    const qint32 thickness = contentHeight();
    if (m_orientation == Qt::Horizontal)
    {
        return {iconRect.x(), 0, iconRect.width(), thickness};
    }
    return {0, iconRect.y(), thickness, iconRect.height()};
}

qint32 DockLayout::mainAxis(const QPoint& position) const
{
    return m_orientation == Qt::Horizontal ? position.x() : position.y();
}

qsizetype DockLayout::indexAt(const QPoint& position, qsizetype count) const
{
    const bool horizontal = m_orientation == Qt::Horizontal;
    // 交叉轴认「图标可放大到的区域」而不是未放大的图标本体：放大后图标会占满
    // verticalPadding … contentHeight - verticalPadding 这一段，只认本体的话光标停在
    // 放大图标的上/下沿会命中失败，悬停、点击、右键与拖放一起失效
    const qint32 crossStart = m_metrics.verticalPadding;
    const qint32 crossEnd = contentHeight() - m_metrics.verticalPadding;
    const qint32 crossPos = horizontal ? position.y() : position.x();
    const qint32 mainPos = horizontal ? position.x() : position.y();

    if (crossPos < crossStart || crossPos >= crossEnd)
    {
        return kNoIndex;
    }

    // 逐项比较：分隔符比图标窄，不能用「下标 = 相对位移 / 固定步长」的算法
    for (qsizetype index = 0; index < count; ++index)
    {
        const qint32 start = itemOffsetAt(index);
        if (mainPos >= start && mainPos < start + itemWidthAt(index))
        {
            return index;
        }
        if (mainPos < start)
        {
            // 落在两个条目之间的间距里
            return kNoIndex;
        }
    }
    return kNoIndex;
}

qsizetype DockLayout::insertionIndexAt(const QPoint& position, qsizetype count) const
{
    const qint32 cursor = mainAxis(position);
    // 「中心在光标之前」的条目数就是插入下标：0 表示插到最前，count 表示追加到末尾。
    // 用静止矩形：让位偏移只影响观感，命中不能跟着它一起动
    qsizetype index = 0;
    for (qsizetype i = 0; i < count; ++i)
    {
        const QRect rect = iconRect(i, count);
        if (rect.isEmpty())
        {
            continue;
        }
        if (mainAxis(rect.center()) < cursor)
        {
            ++index;
        }
    }
    return index;
}

QRect DockLayout::centeredBarRect(const QRect& screenArea, qint32 barLength, qint32 barThickness,
                                  qint32 margin, Qt::Edge edge)
{
    if (screenArea.isEmpty() || barThickness <= 0)
    {
        return {};
    }

    if (orientationFor(edge) == Qt::Horizontal)
    {
        // 窄屏或超宽任务栏时至少保留 1px，避免窗口宽度为 0 后完全不可见
        const qint32 available = std::max(1, screenArea.width() - 2 * margin);
        const qint32 length = std::min(barLength, available);
        const qint32 x = screenArea.x() + (screenArea.width() - length) / 2;
        const qint32 y = (edge == Qt::TopEdge) ? screenArea.top() + margin
                                               : screenArea.bottom() + 1 - barThickness - margin;
        return {x, y, length, barThickness};
    }

    const qint32 available = std::max(1, screenArea.height() - 2 * margin);
    const qint32 length = std::min(barLength, available);
    const qint32 y = screenArea.y() + (screenArea.height() - length) / 2;
    const qint32 x = (edge == Qt::LeftEdge) ? screenArea.left() + margin
                                            : screenArea.right() + 1 - barThickness - margin;
    return {x, y, barThickness, length};
}

qsizetype DockLayout::nearestIndex(qint32 mainPos, qsizetype count) const
{
    if (count <= 0)
    {
        return -1;
    }

    const bool horizontal = m_orientation == Qt::Horizontal;
    qsizetype bestIndex = 0;
    qint32 bestDistance = std::numeric_limits<qint32>::max();
    for (qsizetype index = 0; index < count; ++index)
    {
        const QRect rect = iconRect(index, count);
        const qint32 center =
            horizontal ? rect.x() + rect.width() / 2 : rect.y() + rect.height() / 2;
        const qint32 distance = std::abs(mainPos - center);
        if (distance < bestDistance)
        {
            bestDistance = distance;
            bestIndex = index;
        }
    }
    return bestIndex;
}

qsizetype DockLayout::indexAtMagnified(const QPoint& position, qsizetype count,
                                       const QList<qreal>& scales, const QList<qreal>& offsets,
                                       qint32 mainShift) const
{
    if (count <= 0)
    {
        return kNoIndex;
    }

    const bool horizontal = m_orientation == Qt::Horizontal;
    // 交叉轴语义与静止布局完全一致：只认「图标可放大到的那一段」，
    // 条两端的留白不参与命中
    const qint32 crossStart = m_metrics.verticalPadding;
    const qint32 crossEnd = contentHeight() - m_metrics.verticalPadding;
    const qint32 crossPos = horizontal ? position.y() : position.x();
    const qint32 mainPos = horizontal ? position.x() : position.y();
    if (crossPos >= crossStart && crossPos < crossEnd)
    {
        // 逐项比对变换后的矩形：静止矩形在放大后既偏了中心也短了一截，不能拿来做命中
        qsizetype nearest = kNoIndex;
        qint32 nearestDistance = std::numeric_limits<qint32>::max();
        qint32 rowStart = std::numeric_limits<qint32>::max();
        qint32 rowEnd = std::numeric_limits<qint32>::min();
        for (qsizetype index = 0; index < count; ++index)
        {
            QRect rest = iconRect(index, count);
            if (rest.isEmpty())
            {
                continue;
            }
            rest.translate(horizontal ? QPoint(mainShift, 0) : QPoint(0, mainShift));
            const qreal scale = scales.value(index, 1.0);
            const qreal offset = offsets.value(index, 0.0);
            const QRect rect = magnifiedItemRect(rest, scale, offset, m_orientation);
            if (rect.isEmpty())
            {
                continue;
            }
            const qint32 start = horizontal ? rect.x() : rect.y();
            const qint32 extent = horizontal ? rect.width() : rect.height();
            if (mainPos >= start && mainPos < start + extent)
            {
                return index;
            }
            // 间距兜底只挑**可放大的**条目：分隔符只有 10px 宽，旁边 12px 的间距里
            // 任意点离它中心都比离邻居图标近，拿它兜底会让悬停间隙弹出分隔符的 tooltip、
            // 按下直接变成拖分隔符。压在分隔符线本身仍在上面的包含判定里返回它
            rowStart = std::min(rowStart, start);
            rowEnd = std::max(rowEnd, start + extent);
            if (m_dividers.contains(index))
            {
                continue;
            }
            const qint32 distance = std::abs(mainPos - (start + extent / 2));
            if (distance < nearestDistance)
            {
                nearestDistance = distance;
                nearest = index;
            }
        }
        // 间距里：判给主轴中心最近的**可放大**条目。放大后条目之间仍然留着 spacing，
        // 用户点的却是看得见的图标，判成「空」会让悬停与点击一起失效。
        // 整条两端之外（内边距区）不算，保持「留白不可点」的既有语义
        if (nearest != kNoIndex && mainPos >= rowStart && mainPos < rowEnd)
        {
            return nearest;
        }
    }
    return kNoIndex;
}

qint32 DockLayout::iconSize() const
{
    return m_metrics.iconSize;
}

QList<qint32> warmIconSizes(qint32 minSize, qint32 maxSize, qint32 maxSteps)
{
    QList<qint32> sizes;
    if (minSize <= 0 || maxSize < minSize || maxSteps <= 0)
    {
        return sizes;
    }

    const qint32 span = maxSize - minSize;
    // 档位够少（不超过 maxSteps 个）时逐像素预热；跨度大时等步长抽样
    const qint32 step = (span <= maxSteps - 1) ? 1 : (span + maxSteps - 1) / maxSteps;
    for (qint32 size = minSize; size <= maxSize; size += step)
    {
        sizes.append(size);
    }
    // 跨度不是步长整数倍时循环末项会小于 maxSize：峰值尺寸必须预热，单独补上
    if (sizes.last() != maxSize)
    {
        sizes.append(maxSize);
    }
    return sizes;
}

QRect magnifiedItemRect(const QRect& restRect, qreal scale, qreal offset,
                        Qt::Orientation orientation)
{
    if (restRect.isEmpty() || !std::isfinite(scale) || scale <= 0.0)
    {
        return {};
    }
    // 契约是「只放大不缩小」：宿主误把 0..1 的权重当倍率传进来时按 1 处理，
    // 否则图标会缩到比静止尺寸还小，与「悬停突出」的语义相反
    const qreal appliedScale = std::max<qreal>(1.0, scale);
    const qreal shift = std::isfinite(offset) ? offset : 0.0;
    const bool horizontal = orientation == Qt::Horizontal;

    // 两条轴都以静止中心为基准：交叉轴中心因此保持不变，图标仍在条厚内居中
    const qreal mainCenter =
        (horizontal
             ? static_cast<qreal>(restRect.x()) + static_cast<qreal>(restRect.width()) / 2.0
             : static_cast<qreal>(restRect.y()) + static_cast<qreal>(restRect.height()) / 2.0) +
        shift;
    const qreal crossCenter =
        (horizontal
             ? static_cast<qreal>(restRect.y()) + static_cast<qreal>(restRect.height()) / 2.0
             : static_cast<qreal>(restRect.x()) + static_cast<qreal>(restRect.width()) / 2.0);

    const qreal mainExtent = static_cast<qreal>(horizontal ? restRect.width() : restRect.height());
    const qreal crossExtent = static_cast<qreal>(horizontal ? restRect.height() : restRect.width());
    // 尺寸取整、起点由「新中心 - 新尺寸的一半」再取整：直接缩 left/top 会让偶数宽度
    // 向下取整，峰值整体偏半像素
    const qint32 scaledMain = qMax<qint32>(1, qRound(mainExtent * appliedScale));
    const qint32 scaledCross = qMax<qint32>(1, qRound(crossExtent * appliedScale));
    const qint32 mainStart = qRound(mainCenter - static_cast<qreal>(scaledMain) / 2.0);
    const qint32 crossStart = qRound(crossCenter - static_cast<qreal>(scaledCross) / 2.0);

    return horizontal ? QRect(mainStart, crossStart, scaledMain, scaledCross)
                      : QRect(crossStart, mainStart, scaledCross, scaledMain);
}

QRect previewPanelRect(const QRect& anchorGlobalRect, const QSize& previewSize, Qt::Edge edge,
                       const QRect& screenArea)
{
    if (anchorGlobalRect.isEmpty() || previewSize.isEmpty())
    {
        return {};
    }

    const qint32 w = previewSize.width();
    const qint32 h = previewSize.height();
    const QPoint center = anchorGlobalRect.center();
    qint32 x = 0;
    qint32 y = 0;
    switch (edge)
    {
        case Qt::TopEdge:
            // 顶边停靠：预览条放到图标下方。放上方会整块跑出屏幕顶边，用户既看不到
            // 也点不到（点击激活路径因此永远够不着）
            x = center.x() - w / 2;
            y = anchorGlobalRect.bottom() + 1 + kPreviewPanelGap;
            break;
        case Qt::LeftEdge:
            // 左边停靠：放到图标右侧。放上方会压在竖列里上方那个图标上——预览条接收鼠标，
            // 那个图标会既悬停不到、也点不到
            x = anchorGlobalRect.right() + 1 + kPreviewPanelGap;
            y = center.y() - h / 2;
            break;
        case Qt::RightEdge:
            // 右边停靠：放到图标左侧，理由同上
            x = anchorGlobalRect.left() - kPreviewPanelGap - w;
            y = center.y() - h / 2;
            break;
        case Qt::BottomEdge:
        default:
            // 底边停靠（以及非法组合值的兜底）：放到图标上方
            x = center.x() - w / 2;
            y = anchorGlobalRect.top() - kPreviewPanelGap - h;
            break;
    }

    // 夹取到屏幕可用区：顶 / 右停靠时锚点贴着屏幕边，不夹会让预览条跑出屏幕。
    // 预览条比可用区还大时贴住可用区左上角（std::clamp 的上界因此要先保证 >= 下界）
    if (!screenArea.isEmpty())
    {
        const qint32 maxX = std::max(screenArea.left(), screenArea.right() + 1 - w);
        const qint32 maxY = std::max(screenArea.top(), screenArea.bottom() + 1 - h);
        x = std::clamp(x, screenArea.left(), maxX);
        y = std::clamp(y, screenArea.top(), maxY);
    }
    return {x, y, w, h};
}

QRect previewKeepAliveZone(const QRect& iconGlobalRect, const QRect& previewGlobalRect)
{
    // 退化输入（空矩形 / 无效矩形）只保留有效的一侧并小幅外扩：直接参与求并会把
    // 空矩形当成 (0,0) 处的点，算出横跨整块屏幕的巨区
    if (previewGlobalRect.isEmpty())
    {
        if (iconGlobalRect.isEmpty())
        {
            return {};
        }
        return iconGlobalRect.adjusted(-kPreviewKeepAlivePad, -kPreviewKeepAlivePad,
                                       kPreviewKeepAlivePad, kPreviewKeepAlivePad);
    }
    if (iconGlobalRect.isEmpty())
    {
        return previewGlobalRect.adjusted(-kPreviewKeepAlivePad, -kPreviewKeepAlivePad,
                                          kPreviewKeepAlivePad, kPreviewKeepAlivePad);
    }

    const qint32 pad = kPreviewKeepAlivePad;
    // 间隙方向：两矩形在某一轴上分离，走廊就沿该轴连接它们
    const bool separatedOnY = previewGlobalRect.bottom() < iconGlobalRect.top() ||
                              previewGlobalRect.top() > iconGlobalRect.bottom();
    const bool separatedOnX = previewGlobalRect.right() < iconGlobalRect.left() ||
                              previewGlobalRect.left() > iconGlobalRect.right();

    if (separatedOnY && !separatedOnX)
    {
        // 走廊横向只取图标跨度 + 外扩：预览条再宽也不会把保活带撑到整排 dock。
        // 纵向从图标近边贯穿到预览条远边，让「图标 → 间隙 → 预览条」一路连续；
        // 预览条在图标上方时向上贯穿，在下方时向下贯穿
        const bool previewAbove = previewGlobalRect.bottom() < iconGlobalRect.top();
        const QPoint start(iconGlobalRect.left() - pad,
                           previewAbove ? previewGlobalRect.top() : iconGlobalRect.top() - pad);
        const QPoint end(iconGlobalRect.right() + pad,
                         previewAbove ? iconGlobalRect.bottom() + pad : previewGlobalRect.bottom());
        return {start, end};
    }
    if (separatedOnX && !separatedOnY)
    {
        // 左右分离时走廊沿 x 方向，纵向只取图标跨度 + 外扩
        const bool previewLeft = previewGlobalRect.right() < iconGlobalRect.left();
        const QPoint start(previewLeft ? previewGlobalRect.left() : iconGlobalRect.left() - pad,
                           iconGlobalRect.top() - pad);
        const QPoint end(previewLeft ? iconGlobalRect.right() + pad : previewGlobalRect.right(),
                         iconGlobalRect.bottom() + pad);
        return {start, end};
    }

    // 两轴都分离（斜对角）或两轴都相交：没有单一直线走廊，取两端外接矩形。
    // 实际布局里预览条总以图标为锚点居中显示在图标上方，不会落到这两个分支
    return iconGlobalRect.united(previewGlobalRect).adjusted(-pad, -pad, pad, pad);
}
qsizetype dragMovedIndex(qsizetype index, qsizetype from, qsizetype to)
{
    if (from == to || from < 0 || to < 0)
    {
        return index;
    }
    // 被拖条目自身落到目标槽：调用方若要「跟光标」的自己跳过它
    if (index == from)
    {
        return to;
    }
    if (from < to && index > from && index <= to)
    {
        return index - 1;
    }
    if (from > to && index >= to && index < from)
    {
        return index + 1;
    }
    return index;
}

QList<qreal> DockLayout::dragReorderMainOffsets(qsizetype count, qsizetype from, qsizetype to) const
{
    QList<qreal> offsets;
    offsets.fill(0.0, qMax<qsizetype>(0, count));
    if (count <= 0 || from < 0 || to < 0 || from >= count || to >= count || from == to)
    {
        return offsets;
    }

    // 目标版面：与松手后的 moveItem 一致，先把分隔符集合按同一规则搬过去
    DockLayout shifted = *this;
    QSet<qsizetype> dividers;
    for (const qsizetype divider : m_dividers)
    {
        // 被拖条目自身要从 from 搬到 to，dragMovedIndex 已经处理；其余按同一规则搬
        dividers.insert(dragMovedIndex(divider, from, to));
    }
    shifted.m_dividers = dividers;

    const bool horizontal = m_orientation == Qt::Horizontal;
    for (qsizetype index = 0; index < count; ++index)
    {
        if (index == from)
        {
            continue;
        }
        const qsizetype target = dragMovedIndex(index, from, to);
        const QRect nowRect = iconRect(index, count);
        const QRect targetRect = shifted.iconRect(target, count);
        const qint32 nowMain = horizontal ? nowRect.x() : nowRect.y();
        const qint32 targetMain = horizontal ? targetRect.x() : targetRect.y();
        offsets[index] = static_cast<qreal>(targetMain - nowMain);
    }
    return offsets;
}
}  // namespace my_dock::dock
