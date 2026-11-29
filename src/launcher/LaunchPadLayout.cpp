/**
 * @file   LaunchPadLayout.cpp
 * @brief  启动台网格几何的纯计算实现（判据见头文件）。
 */
#include <algorithm>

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

    // 至少给一列留出宽度：区域再窄也不会把图标压到 0
    const qint32 maxIconByColumn = qMax<qint32>(input.minIconSize, areaWidth) - input.cellPadH * 2;
    const qint32 iconSize = qBound<qint32>(
        input.minIconSize, qMin(input.iconExtent, maxIconByColumn), input.iconExtent);
    layout.effectiveIconSize = iconSize;

    // 槽位边长：图标 × 倍率，但不超过放置区宽度（否则一屏连一列都放不下、网格会溢出）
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
