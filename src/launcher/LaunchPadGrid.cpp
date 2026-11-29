/**
 * @file   LaunchPadGrid.cpp
 * @brief  启动台网格纯几何的实现。
 */

#include <algorithm>

#include "launcher/LaunchPadGrid.hpp"

namespace my_dock::launcher
{
qsizetype columnsFor(qint32 areaWidth, qint32 cellWidth)
{
    if (cellWidth <= 0 || areaWidth <= 0)
    {
        return 1;
    }
    return qMax<qsizetype>(1, static_cast<qsizetype>(areaWidth / cellWidth));
}

QRect cellRectForSlot(const LaunchPadGrid& grid, qint32 slot)
{
    if (slot < 0 || grid.columns < 1 || grid.cellSize.width() <= 0 || grid.cellSize.height() <= 0)
    {
        return {};
    }
    const qsizetype row = static_cast<qsizetype>(slot) / grid.columns;
    const qsizetype column = static_cast<qsizetype>(slot) % grid.columns;
    return QRect(grid.origin.x() + static_cast<qint32>(column) * grid.cellSize.width(),
                 grid.origin.y() + static_cast<qint32>(row) * grid.cellSize.height(),
                 grid.cellSize.width(), grid.cellSize.height());
}
qint32 dropSlotFor(const LaunchPadGrid& grid, const QRect& area, const QPoint& position,
                   const QList<qint32>& takenSlots)
{
    if (grid.cellSize.width() <= 0 || grid.cellSize.height() <= 0 || grid.columns < 1 ||
        !area.isValid())
    {
        return -1;
    }
    const qint32 gridLeft = grid.origin.x();
    const qint32 gridRight = gridLeft + static_cast<qint32>(grid.columns) * grid.cellSize.width();
    const qint32 gridTop = grid.origin.y();
    // 上下方向：不在放置区域内、或落在网格起始行之上就该取消。
    // 下边界不再单独判：网格行高整除不了区域高度时，最后一行会越过 area.bottom()，
    // 而 area.contains() 已经把区域外的点拦掉了（再算「可见行数」只会得到恒假的死条件）
    if (!area.contains(position) || position.y() < gridTop)
    {
        return -1;
    }
    // 块左侧留白：排到最前
    if (position.x() < gridLeft)
    {
        return 0;
    }
    if (position.x() >= gridRight)
    {
        // 块右侧留白：放到「光标所在行」最后一个已占槽位之后，避免在下方的行往右拖时跳回上面的行
        const qsizetype row = (position.y() - gridTop) / grid.cellSize.height();
        const qint32 rowFirst = static_cast<qint32>(row * grid.columns);
        qint32 lastInRow = rowFirst - 1;
        for (const qint32 slot : takenSlots)
        {
            if (slot >= rowFirst && slot < static_cast<qint32>((row + 1) * grid.columns))
            {
                lastInRow = qMax(lastInRow, slot);
            }
        }
        return lastInRow + 1;
    }
    // 块内：行优先槽位号（列号夹在最后一列内，防止点在格线右侧的余数）
    const qsizetype column = (position.x() - gridLeft) / grid.cellSize.width();
    const qsizetype row = (position.y() - gridTop) / grid.cellSize.height();
    return static_cast<qint32>(row * grid.columns + qMin<qsizetype>(column, grid.columns - 1));
}

qint32 insertionIndexFor(const LaunchPadGrid& grid, const QPoint& position,
                         const QList<qint32>& takenSlots)
{
    if (takenSlots.isEmpty())
    {
        // 空网格：唯一合法的插入位就是第一个格子
        return 0;
    }
    // 前置条件（窗口侧的唯一构造入口是 slotOf()，恒按槽位升序且非负）：
    // - 乱序会让「线性推进到第一个不在光标之前的条目」提前停下，静默算错下标；
    // - 负槽位混进来会让 lastRow / 条目计数口径不一致。两者都只在 debug 断言里暴露，
    //   release 下不增加分支；调用方必须先过滤成合法槽位再传进来。
    Q_ASSERT(std::is_sorted(takenSlots.cbegin(), takenSlots.cend()));
    Q_ASSERT(std::all_of(takenSlots.cbegin(), takenSlots.cend(),
                         [](qint32 slot)
                         {
                             return slot >= 0;
                         }));
    if (grid.columns < 1 || grid.cellSize.width() <= 0 || grid.cellSize.height() <= 0)
    {
        return 0;
    }

    // 最后一行由「最大槽位」决定：槽位可以不连续，行数随最下面那个条目增长。
    // 升序输入下最大值就是最后一个元素，和下面的计数循环用同一个口径
    const qsizetype lastRow = static_cast<qsizetype>(takenSlots.last()) / grid.columns;

    // 光标行：以网格原点为基准，向上越界归到第 0 行，向下越界归到「全部条目之后」
    const qint32 relativeY = position.y() - grid.origin.y();
    qsizetype row = 0;
    if (relativeY > 0)
    {
        row = static_cast<qsizetype>(relativeY) / static_cast<qsizetype>(grid.cellSize.height());
    }
    if (row > lastRow)
    {
        return static_cast<qint32>(takenSlots.size());
    }

    // 行内列：左侧留白用 -1（本行第一格之前），右侧留白用 columns（本行最后一格之后）
    const qint32 relativeX = position.x() - grid.origin.x();
    qint32 column = -1;
    if (relativeX >= 0)
    {
        column = relativeX / grid.cellSize.width();
        if (column >= static_cast<qint32>(grid.columns))
        {
            column = static_cast<qint32>(grid.columns);
        }
    }

    // 插入下标 = 流式顺序（行优先）严格在光标之前的条目数；takenSlots 已按槽位升序，
    // 因此线性推进到第一个「不在光标之前」的条目即可停下
    qint32 index = 0;
    for (const qint32 slot : takenSlots)
    {
        const qsizetype itemRow = static_cast<qsizetype>(slot) / grid.columns;
        const qsizetype itemColumn = static_cast<qsizetype>(slot) % grid.columns;
        const bool before =
            itemRow < row || (itemRow == row && static_cast<qint32>(itemColumn) < column);
        if (!before)
        {
            break;
        }
        ++index;
    }
    return index;
}
}  // namespace my_dock::launcher
