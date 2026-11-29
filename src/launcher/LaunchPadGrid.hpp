/**
 * @file   LaunchPadGrid.hpp
 * @brief  启动台网格的纯几何：格位尺寸、槽位到矩形的换算。
 *
 * @details
 * 启动台窗口把「网格 + 拖动 + 绘制」都写在同一个类里，格位换算散在 `flowCellRect()`、
 * `dropSlotAt()`、`entryIconRect()` 里，只能靠 GUI 用例间接验证。这里先抽出最基础、
 * 最常用的一层：**槽位 → 矩形** 与 **放置区域 → 列数**。
 *
 * @note 纯 QtCore（QPoint/QRect/QSize），不依赖 QWidget，可无 GUI 单测。
 */

#pragma once

#include <QList>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QtGlobal>

namespace my_dock::launcher
{
/**
 * @brief 网格的几何快照。
 */
struct LaunchPadGrid
{
    QSize cellSize;        ///< 单个格子的尺寸（含名称行）
    QPoint origin;         ///< 第 0 格左上角
    qsizetype columns{1};  ///< 每行列数
};

/**
 * @brief 算一行能放几格。
 * @param area 放置区域宽度（只用到 width）。
 * @param cellWidth 单格宽度。
 * @return 列数，至少 1。
 */
qsizetype columnsFor(qint32 areaWidth, qint32 cellWidth);

/**
 * @brief 槽位 → 格子矩形。
 * @param grid 网格几何。
 * @param slot 槽位（非负）。
 * @return 格子矩形；几何无效或槽位为负时返回空矩形。
 * @note 槽位可以不连续（中间留空），因此这里只按槽位换算，不关心是否被占用。
 */
QRect cellRectForSlot(const LaunchPadGrid& grid, qint32 slot);

/**
 * @brief 算一次拖动落点最终落在哪个槽位。
 * @param grid 网格几何。
 * @param area 放置区域（超出它一律取消）。
 * @param position 判定用的点（启动台传被拖图标的中心）。
 * @param takenSlots 当前页里已被占用的槽位（用于右侧留白「排到本行末尾之后」）。
 * @return 目标槽位；-1 表示取消（落在放置区域外或可见行之外）。
 * @note 规则与窗口一致：
 *       - 上下方向超出可见行或不在放置区域内 → 取消；
 *       - 块左侧留白 → 第 0 槽位（排到最前）；
 *       - 块右侧留白 → 光标所在行最后一个已占槽位之后（不跳回上面的行）；
 *       - 块内 → 行优先槽位号。
 */
qint32 dropSlotFor(const LaunchPadGrid& grid, const QRect& area, const QPoint& position,
                   const QList<qint32>& takenSlots);

/**
 * @brief 算「外部拖入」的插入下标：新条目将出现在第几个条目之前。
 * @param grid 网格几何。
 * @param position 光标位置（窗口坐标），可以在网格块之外。
 * @param takenSlots 当前条目的槽位，**必须按槽位升序且非负**，与列表下标一一对应。
 * @return 插入下标，范围 0..takenSlots.size()；等于 size() 表示追加到末尾。
 *
 * @details 判定规则（与「虚线占位格画在光标所在格」的视觉口径一致）：
 * - 光标所在格 → 插入下标 = 流式顺序（行优先）严格在光标之前的条目数：
 *   占格条目连同其后条目整体后移一格，新条目落在光标所在格；
 * - 光标落在空洞（未占用的格子）上 → 插到它之后第一个条目之前；
 * - 行首左侧留白 → 本行第一个条目之前；行末右侧留白（含越出网格块右边）→ 本行最后一个
 *   条目之后，不跳回上面的行；
 * - 光标在网格起始行之上时**保留列号**（不是一律 0，例如第 0 行第 2 列上方 = 第 2 个条目
 *   之前）；在最后一行之下 → takenSlots.size()；
 * - 只按网格几何判定，不看放置区域：是否「网格外」由调用方决定。
 *
 * @pre takenSlots 必须按槽位升序且非负（窗口侧唯一构造入口是 slotOf()，天然满足）。
 *      debug 构建用 Q_ASSERT 校验前置条件；release 不做过滤，乱序输入会得到错误下标。
 * @note 空列表返回 0，几何非法也返回 0（宁可落在最前也不崩）。
 */
qint32 insertionIndexFor(const LaunchPadGrid& grid, const QPoint& position,
                         const QList<qint32>& takenSlots);
}  // namespace my_dock::launcher
