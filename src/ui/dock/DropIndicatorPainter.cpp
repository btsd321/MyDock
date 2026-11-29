/**
 * @file   DropIndicatorPainter.cpp
 * @brief  拖入落点提示的绘制实现（几何与配色说明见头文件）。
 */
#include <QColor>
#include <QPainter>
#include <QPen>

#include "render/Skin.hpp"
#include "render/SkinPainter.hpp"
#include "ui/dock/DropIndicatorPainter.hpp"

namespace my_dock::ui
{
namespace
{
/// 占位块相对格子矩形的内缩：留出这一圈才看得出「这里是一个空位」而不是图标被涂色。
constexpr qint32 kDropPlaceholderInset = 3;

/// 占位块虚线描边宽度（逻辑像素）。
constexpr qint32 kDropPlaceholderWidth = 2;

/**
 * @brief 按展开进度淡化颜色。
 * @param color 原色（已按皮肤透明度折算）。
 * @param progress 动画进度：0 表示完全透明，1 表示原样。
 * @return 原色的 Alpha 乘上进度后夹到 0–255 的颜色；无效色原样返回。
 * @note 进度只影响 Alpha：传大于 1 的值不会让颜色更浓（Alpha 上限 255）。
 */
QColor fadedColor(const QColor& color, qreal progress)
{
    if (!color.isValid())
    {
        return color;
    }
    QColor result = color;
    result.setAlpha(qBound(0, qRound(static_cast<qreal>(color.alpha()) * progress), 255));
    return result;
}
}  // namespace

void paintDropPlaceholder(QPainter& painter, const dock::DockLayout& layout, const QRect& barRect,
                          qsizetype itemCount, qreal slotStride, const DropIndicatorState& state,
                          const render::SkinSpec& skin)
{
    if (!state.active || !state.insertMode || state.insertIndex < 0 || state.open <= 0.0)
    {
        return;
    }

    const qint32 iconSize = layout.iconSize();
    // 占位块固定在**未让位**的那一格：邻居让开之后，空出来的正是它
    QRect slot;
    if (state.insertIndex < itemCount)
    {
        slot = layout.iconRect(state.insertIndex, itemCount);
    }
    else if (itemCount > 0)
    {
        slot = layout.iconRect(itemCount - 1, itemCount);
        const qint32 stride = qRound(slotStride);
        slot.translate(layout.orientation() == Qt::Horizontal ? QPoint(stride, 0)
                                                              : QPoint(0, stride));
    }
    else
    {
        // 空 dock：直接摆在条中央，尺寸仍是图标边长
        const QPoint center = barRect.center();
        slot = QRect(center.x() - iconSize / 2, center.y() - iconSize / 2, iconSize, iconSize);
    }
    if (slot.isEmpty())
    {
        return;
    }

    const QColor penColor =
        fadedColor(render::blendedOpacity(skin.colors.selection, skin.opacity), state.open);
    const QColor fillColor =
        fadedColor(render::blendedOpacity(skin.colors.hover, skin.opacity), state.open * 0.6);
    QPen pen(penColor, kDropPlaceholderWidth);
    pen.setStyle(Qt::DashLine);
    pen.setCapStyle(Qt::FlatCap);
    painter.setPen(pen);
    painter.setBrush(fillColor);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.drawRoundedRect(slot.adjusted(kDropPlaceholderInset, kDropPlaceholderInset,
                                          -kDropPlaceholderInset, -kDropPlaceholderInset),
                            skin.metrics.hoverRadius, skin.metrics.hoverRadius);
    painter.setBrush(Qt::NoBrush);
}

void paintDropTargetBadge(QPainter& painter, const dock::DockLayout& layout, qsizetype itemCount,
                          const DropIndicatorState& state, const render::SkinPainter& skinPainter)
{
    // 容器落点（Folder / 启动台）共用同一套高亮环 + 「＋」角标：拖到这里是「加进去」，
    // 不展开空槽，只用高亮与角标表达
    if (!state.active || state.badgeIndex < 0 || state.badgeIndex >= itemCount)
    {
        return;
    }
    const render::SkinSpec& skin = skinPainter.skin();
    const QRect iconRect = layout.scaledIconRect(state.badgeIndex, itemCount, layout.iconSize());
    if (iconRect.isEmpty())
    {
        return;
    }

    // 高亮环沿用皮肤悬停高亮的几何（hoverInset / hoverRadius），再套一圈选中色描边：
    // 底边 / 顶边 / 竖直三种停靠下都与其它高亮同形，一眼能认出「松手会加到这个图标里」
    skinPainter.paintHover(painter, iconRect);
    const qint32 inset = qMax<qint32>(1, skin.metrics.hoverInset);
    QPen ring(render::blendedOpacity(skin.colors.selection, skin.opacity), 2);
    painter.setPen(ring);
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(iconRect.adjusted(-inset, -inset, inset, inset),
                            skin.metrics.hoverRadius, skin.metrics.hoverRadius);

    // 「＋」角标：右上角小圆 + 两条短线，尺寸随图标边长走（48px 图标约 16px 角标）
    const qint32 badge = qMax<qint32>(12, qRound(static_cast<qreal>(layout.iconSize()) * 0.34));
    const QRect badgeRect(iconRect.right() - badge / 2, iconRect.top() - badge / 2, badge, badge);
    painter.setPen(Qt::NoPen);
    painter.setBrush(render::blendedOpacity(skin.colors.selection, skin.opacity));
    painter.drawEllipse(badgeRect);

    QPen plusPen(render::blendedOpacity(skin.colors.text, skin.opacity),
                 qMax<qint32>(1, qRound(static_cast<qreal>(badge) * 0.12)));
    plusPen.setCapStyle(Qt::RoundCap);
    painter.setPen(plusPen);
    const QPoint center = badgeRect.center();
    const qint32 arm = qRound(static_cast<qreal>(badge) * 0.24);
    painter.drawLine(center.x() - arm, center.y(), center.x() + arm, center.y());
    painter.drawLine(center.x(), center.y() - arm, center.x(), center.y() + arm);
    painter.setBrush(Qt::NoBrush);
}
}  // namespace my_dock::ui
