/**
 * @file   MagnifyFrame.hpp
 * @brief  把「本帧放大结果」映射成矩形与命中：变换后条目矩形、拖拽期间退回静止命中。
 *
 * @details
 * 放大帧只描述「每个条目放大多少、位移多少、两端各长了多少」（见 `MagnifyLayout`），
 * 窗口还需要两个派生结论：
 * - 某个条目这一帧画在哪：静止矩形先整体平移窗口相对静止矩形的位移，再按该条目的
 *   倍率与位移做 `magnifiedItemRect` 变换；
 * - 光标命中了哪个条目：拖拽期间放大强度为 0，必须按**静止布局**命中，与让位 / 插入位
 *   的几何同源；其余情况按变换后的矩形命中。
 *
 * @note 纯几何，只依赖 `DockLayout` / `MagnifyLayout`，可无 GUI 单测。
 */
#pragma once

#include <QPoint>
#include <QRect>
#include <QtGlobal>

#include "dock/DockLayout.hpp"
#include "dock/MagnifyLayout.hpp"

namespace my_dock::dock
{
/**
 * @brief 某个条目在本帧的绘制矩形。
 * @param layout 当前布局（静止几何）。
 * @param frame 本帧放大结果。
 * @param leadingShift 加到静止几何上的位移（= 静止条起点 − 本帧窗口起点，窗口向起点侧
 *        变长时为正），与绘制里translate 的方向一致。
 * @param index 条目下标。
 * @param count 条目总数。
 * @return 变换后的矩形；下标越界或静止矩形为空时返回空矩形。
 */
QRect frameItemRect(const DockLayout& layout, const MagnifyLayout& frame, qint32 leadingShift,
                    qsizetype index, qsizetype count);

/**
 * @brief 命中测试：光标落在哪个条目上。
 * @param layout 当前布局。
 * @param frame 本帧放大结果。
 * @param leadingShift 加到静止几何上的位移（含义同 `frameItemRect()`）。
 * @param position 相对 dock 窗口左上角的坐标（当前帧坐标系）。
 * @param count 条目总数。
 * @param dragGeometry true 表示拖拽期间（放大强度为 0），按静止布局命中。
 * @return 条目下标；未命中返回 -1。
 * @note 两种模式下「落在两个条目之间的间距」语义相反：`dragGeometry` 为 true 时直接返回
 *       -1（静止命中不做兜底），否则由 `DockLayout::indexAtMagnified()` 兜底到主轴中心
 *       最近的条目——拖拽落点不能跟着放大兜底走。
 */
qsizetype hitIndexAt(const DockLayout& layout, const MagnifyLayout& frame, qint32 leadingShift,
                     const QPoint& position, qsizetype count, bool dragGeometry);
}  // namespace my_dock::dock
