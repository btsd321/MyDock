/**
 * @file   LaunchPadLayout.cpp
 * @brief  启动台网格几何的纯计算实现（判据见头文件）。
 */
#include "launcher/LaunchPadGrid.hpp"
#include "launcher/LaunchPadLayout.hpp"

namespace my_dock::launcher
{
bool LaunchPadLayout::isValid() const
{
    return gridArea.isValid() && cellSize.width() > 0 && cellSize.height() > 0 && columns > 0;
}

LaunchPadLayout computeLaunchPadLayout(const LaunchPadLayoutInput& input)
{
    LaunchPadLayout layout;
    const QSize window = input.windowSize;
    if (window.width() <= 0 || window.height() <= 0)
    {
        return layout;
    }

    // 放置区：宽高各占窗口的 areaPercent%（整体居中），内容从顶部往下排
    const qint32 areaWidth = qRound(static_cast<qreal>(window.width()) * input.areaPercent / 100.0);
    const qint32 areaHeight =
        qRound(static_cast<qreal>(window.height()) * input.areaPercent / 100.0);
    layout.gridArea = QRect(0 + (window.width() - areaWidth) / 2,
                            0 + (window.height() - areaHeight) / 2, areaWidth, areaHeight);

    // 至少给一列留出宽度：区域再窄也不会把图标压到 0。
    // 设置里的图标边长可能被写成低于下限的值，先把上限抬到下限，避免 qBound 断言
    const qint32 iconCeiling = qMax<qint32>(input.minIconSize, input.iconExtent);
    const qint32 maxIconByColumn = qMax<qint32>(input.minIconSize, areaWidth) - input.cellPadH * 2;
    const qint32 iconSize =
        qBound<qint32>(input.minIconSize, qMin(iconCeiling, maxIconByColumn), iconCeiling);
    layout.effectiveIconSize = iconSize;

    // 槽位边长：图标 × 倍率，倍率那一路被放置区宽度封顶（否则一屏连一列都放不下）；
    // 最终宽度取它与「图标 + 左右内边距」的较大者——区域极窄时宁可略宽也不压缩图标
    const qint32 cellSide = qMin<qint32>(
        areaWidth, qMax<qint32>(iconSize + input.cellPadH * 2,
                                qRound(static_cast<qreal>(iconSize) *
                                       static_cast<qreal>(input.cellSizePercent) / 100.0)));
    layout.cellSize = QSize(
        qMax(cellSide, iconSize + input.cellPadH * 2),
        qMax(cellSide + input.labelExtent, iconSize + input.cellPadV * 2 + input.labelExtent));

    // 网格只由「放置区宽度 ÷ 格子宽度」决定，和条目多少无关：空网格也要能作为落点
    layout.columns = static_cast<qint32>(columnsFor(areaWidth, layout.cellSize.width()));
    return layout;
}
}  // namespace my_dock::launcher
