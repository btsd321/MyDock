/**
 * @file   DropIndicatorPainter.hpp
 * @brief  外部拖入的落点提示绘制：插入位占位块与容器落点角标。
 *
 * @details
 * 拖放提示只在拖拽期间出现，形状由「布局里的哪一格」决定，配色来自皮肤
 * （选中色描边 + 悬停色填充）。本模块只负责把一份落点快照画出来，落点由调用方算好；
 * 因为不读写窗口状态，也可以画到 `QImage` 上做像素断言。
 *
 * @note 只依赖 QtGui 与布局层，不依赖 `DockWindow`。
 */
#pragma once

#include <QRect>

#include "dock/DockLayout.hpp"

class QPainter;

namespace my_dock::render
{
struct SkinSpec;
class SkinPainter;
}  // namespace my_dock::render

namespace my_dock::ui
{
/**
 * @brief 当前拖入落点的只读快照。
 */
struct DropIndicatorState
{
    bool active{false};         ///< 指示器是否可见（拖拽在 dock 上）
    bool insertMode{false};     ///< 是否「在 dock 里插入新图标」
    qsizetype insertIndex{-1};  ///< 插入位（0..条目数），非插入模式为 -1
    qsizetype badgeIndex{-1};   ///< 容器落点（Folder / 启动台），没有则为 -1
    qreal open{0.0};            ///< 占位块展开进度 0..1
};

/**
 * @brief 画插入位占位块（虚线圆角框 + 半透明填充）。
 * @param painter 目标画笔（坐标系为 dock 窗口局部坐标）。
 * @param layout 当前布局（决定空 dock 与追加到末尾时的格子位置）。
 * @param barRect 窗口矩形（空 dock 时占位块摆在条中央）。
 * @param itemCount 条目总数。
 * @param slotStride 一格沿主轴的步进（图标边长 + 间距）。
 * @param state 落点快照。
 * @param skin 当前皮肤。
 * @note 配色与几何都只读入参：同一份快照在任何调用点画出的结果一致。
 */
void paintDropPlaceholder(QPainter& painter, const dock::DockLayout& layout, const QRect& barRect,
                          qsizetype itemCount, qreal slotStride, const DropIndicatorState& state,
                          const render::SkinSpec& skin);

/**
 * @brief 画容器落点角标（高亮环 + 「＋」）。
 * @param painter 目标画笔。
 * @param layout 当前布局。
 * @param itemCount 条目总数。
 * @param state 落点快照（使用 `badgeIndex`）。
 * @param skinPainter 皮肤绘制器：悬停高亮与描边 / 角标配色都从它的 `skin()` 取，
 *                    保证同一个图标上的两种高亮来自同一份皮肤。
 */
void paintDropTargetBadge(QPainter& painter, const dock::DockLayout& layout, qsizetype itemCount,
                          const DropIndicatorState& state, const render::SkinPainter& skinPainter);
}  // namespace my_dock::ui
