/**
 * @file   MagnifyCursor.hpp
 * @brief  把指针坐标换算成放大内核的「光标位置」（沿主轴、已夹到条范围）。
 *
 * @details
 * 放大内核只认一个数：光标在主轴上离**第一个图标起点**有多远，范围是 `[0, span]`，
 * 其中 span 是首图标起点到末图标终点的距离。换算必须用**屏幕坐标**而不是窗口局部
 * 坐标：悬停放大时窗口会变长，局部坐标会整体漂移一个 leading，反推峰值会跟着偏。
 *
 * @note 纯几何，只依赖 `DockLayout` 与 QRect/QPoint，可无 GUI 单测。
 */
#pragma once

#include <QPoint>
#include <QRect>
#include <QtGlobal>

#include "dock/DockLayout.hpp"

namespace my_dock::dock
{
/**
 * @brief 光标沿主轴的取值范围。
 * @param layout 当前布局。
 * @param count 条目总数。
 * @return 首图标起点到末图标终点的距离；没有条目时返回 0。
 */
qreal magnifyCursorSpan(const DockLayout& layout, qsizetype count);

/**
 * @brief 指针在放大坐标系里的光标位置。
 * @param layout 当前布局。
 * @param count 条目总数。
 * @param restRect 完全显示时的窗口矩形（**屏幕坐标**），用它的左上角作为静止原点。
 * @param pointerGlobal 指针屏幕坐标。
 * @return 光标位置，已夹到 `[0, magnifyCursorSpan()]`；没有条目或矩形为空时返回 -1。
 * @note 扫出条外时峰值停在最近的一端，不会突然消失。
 * @note 「指针是否已知」由调用方判断：本函数只认坐标，未收到鼠标事件时调用方不要再调用
 *       （默认的 (0,0) 会被当成真实光标，峰值直接跳到第一个图标）。
 */
qreal magnifyCursorValue(const DockLayout& layout, qsizetype count, const QRect& restRect,
                         const QPoint& pointerGlobal);
}  // namespace my_dock::dock
