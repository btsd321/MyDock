/**
 * @file   FolderMenuLayout.hpp
 * @brief  文件夹菜单的几何计算：窗口尺寸 / 位置、可见范围与每个条目的矩形。
 *
 * @details
 * 从 `FolderMenu` 里抽出来的协作者：只依赖条目列表、字体度量与屏幕可用区域，不依赖
 * QWidget，因此可以在无 GUI 用例里直接验证「一次最多显示 N 项」「滚动窗口」「贴边夹紧」。
 * 菜单窗口只负责把 `windowRect()` 应用到 `resize()+move()`，绘制与命中测试都查这个对象。
 *
 * @note 坐标口径：`entryRect()` / `pillRect()` / `iconRect()` 是**窗口本地坐标**，
 *       `windowRect()` 是屏幕坐标。
 */
#pragma once

#include <QFontMetrics>
#include <QList>
#include <QRect>
#include <QString>
#include <Qt>
#include <QtGlobal>

#include "ui/common/FolderMenuEntry.hpp"

namespace my_dock::ui
{
/// 单行高度（图标区 + 上下留白）。
inline constexpr qint32 kFolderRowHeight = 40;
/// 条目图标边长。
inline constexpr qint32 kFolderIconSize = 32;
/// 名称药丸高度与圆角。
inline constexpr qint32 kFolderPillHeight = 24;
inline constexpr qint32 kFolderPillRadius = 12;
/// 名称药丸左右内边距。
inline constexpr qint32 kFolderPillPadH = 10;
/// 名称文字最大宽度（超出省略号）。
inline constexpr qint32 kFolderPillMaxTextWidth = 168;
/// 药丸右边缘与图标左边缘之间的距离。
inline constexpr qint32 kFolderPillGap = 8;
/// 分隔线在主轴上的厚度。
inline constexpr qint32 kFolderSeparatorExtent = 9;
/// 面板内边距与菜单和锚点之间的间距。
inline constexpr qint32 kFolderPadding = 8;
inline constexpr qint32 kFolderGap = 6;
/// 滚动条粗细。
inline constexpr qint32 kFolderScrollBarWidth = 3;

/**
 * @brief 一次布局的结果与查询入口。
 */
class FolderMenuLayout final
{
public:
    /**
     * @brief 按条目、字体与屏幕可用区域计算窗口几何。
     * @param entries 条目列表（名称与分隔线参与测量）。
     * @param metrics 名称药丸使用的字体度量。
     * @param maxVisibleItems 一次最多显示的条目数（1–20 由调用方夹紧）。
     * @param firstVisible 期望的滚动起点；超出合法区间时会被夹回。
     * @param anchorEdge dock 停靠边（左右为横排，上下为竖排）。
     * @param anchorRect 锚点图标的屏幕矩形（菜单贴它弹出）。
     * @param availableGeometry 锚点所在屏幕的可用区域（菜单不越界）。
     */
    void compute(const QList<FolderMenuEntry>& entries, const QFontMetrics& metrics,
                 qint32 maxVisibleItems, qsizetype firstVisible, Qt::Edge anchorEdge,
                 const QRect& anchorRect, const QRect& availableGeometry);

    /// @brief 窗口矩形（屏幕坐标，含位置与尺寸）。
    QRect windowRect() const;

    /// @brief 夹紧后的滚动起点（绝对下标）。
    qsizetype firstVisible() const;

    /// @brief 本次布局实际显示的条目数。
    qsizetype visibleCount() const;

    /// @brief 内宽（竖排时各行共用的内容宽度，横排时是可见内容总长）。
    qint32 innerWidth() const;

    /// @brief 是否横排（左右 dock）。
    bool isHorizontal() const;

    /**
     * @brief 条目矩形（窗口本地坐标）。
     * @param index 绝对下标。
     * @return 矩形；不可见或越界时为空。
     */
    QRect entryRect(qsizetype index) const;

    /**
     * @brief 名称药丸矩形（窗口本地坐标）。
     * @param index 绝对下标。
     * @return 矩形；分隔线、不可见或越界时为空。
     */
    QRect pillRect(qsizetype index) const;

    /**
     * @brief 图标矩形（窗口本地坐标）。
     * @param index 绝对下标。
     * @return 矩形；分隔线、不可见或越界时为空。
     */
    QRect iconRect(qsizetype index) const;

    /**
     * @brief 名称药丸宽度（已按上限截断文本）。
     * @param index 绝对下标。
     * @return 逻辑像素宽度；分隔线或越界返回 0。
     */
    qint32 pillWidth(qsizetype index) const;

    /**
     * @brief 条目在主轴上的长度。
     * @param index 绝对下标。
     * @return 分隔线为 kFolderSeparatorExtent；竖排为行高；横排为内容长度。
     */
    qint32 cellExtent(qsizetype index) const;

    /**
     * @brief 命中测试。
     * @param position 窗口本地坐标。
     * @return 命中的绝对下标；没有命中返回 -1。
     */
    qsizetype indexAt(const QPoint& position) const;

private:
    /// @brief 一条内容在主轴上的长度（药丸 + 间距 + 图标）。
    qint32 contentExtent(qsizetype index) const;

    QList<qint32> m_pillWidths;   ///< 每个条目的药丸宽度（分隔线为 0）
    QList<QRect> m_entryRects;    ///< 每个可见条目的矩形（不可见为空）
    QRect m_windowRect;           ///< 窗口矩形（屏幕坐标）
    qsizetype m_firstVisible{0};  ///< 夹紧后的滚动起点
    qsizetype m_visibleCount{0};  ///< 实际显示条目数
    qint32 m_innerWidth{0};       ///< 内宽
    bool m_horizontal{false};     ///< 是否横排
};
}  // namespace my_dock::ui
