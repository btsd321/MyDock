/**
 * @file   LaunchPadLayout.hpp
 * @brief  启动台网格几何的纯计算：放置区、格子尺寸与列数。
 *
 * @details
 * 启动台的排版参数有五个来源：窗口尺寸、放置区占比（`areaPercent`）、图标边长、
 * 名称行高度与槽位倍率。它们互相约束，散落在窗口里很容易改一处漏一处：
 * - 放置区按窗口的 `areaPercent` 居中，内容从顶部往下排；
 * - 图标边长受「一列至少放得下」约束，不会被压到下限以下；
 * - 槽位边长 = 图标 × 倍率（这一路被放置区宽度封顶），最终宽度取它与
 *   「图标 + 左右内边距」的较大者，高度再叠加名称行；
 * - 列数只由「放置区宽度 ÷ 槽位宽度」决定，与条目多少无关。
 *
 * 本文件只做这套换算，不碰 Widgets；行数、滚动与原点由窗口按条目槽位另行计算。
 */
#pragma once

#include <QRect>
#include <QSize>
#include <QtGlobal>

namespace my_dock::launcher
{
/**
 * @brief 计算网格几何所需的输入。
 */
struct LaunchPadLayoutInput
{
    QSize windowSize;           ///< 窗口尺寸；任一维非正时结果无效
    qint32 areaPercent{0};      ///< 放置区占窗口的百分比（调用方先夹到合法区间）
    qint32 iconExtent{0};       ///< 设置里的图标边长
    qint32 labelExtent{0};      ///< 名称行总高（不显示名称为 0）
    qint32 cellSizePercent{0};  ///< 槽位倍率（调用方先夹到合法区间）
    qint32 minIconSize{0};      ///< 图标边长下限
    qint32 cellPadH{0};         ///< 图标左右内边距
    qint32 cellPadV{0};         ///< 图标上下内边距
};

/**
 * @brief 网格几何的计算结果。
 */
struct LaunchPadLayout
{
    QRect gridArea;               ///< 居中的放置区；无效表示窗口尺寸还没就绪
    QSize cellSize;               ///< 单个槽位尺寸（含名称行）
    qint32 effectiveIconSize{0};  ///< 实际生效的图标边长（可能被列宽压低）
    qint32 columns{0};            ///< 每行列数

    /// @brief 几何是否可用（窗口已拿到尺寸且列数为正）。
    bool isValid() const;
};

/**
 * @brief 计算网格几何。
 * @param input 计算输入。
 * @return 几何结果；窗口尺寸非正时返回无效结果。
 */
LaunchPadLayout computeLaunchPadLayout(const LaunchPadLayoutInput& input);
}  // namespace my_dock::launcher
