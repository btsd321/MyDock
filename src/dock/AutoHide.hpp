/**
 * @file   AutoHide.hpp
 * @brief  dock 自动隐藏的几何计算与唤出判定（纯逻辑，可脱离 GUI 单测）。
 *
 * @details
 * 支持四边停靠：隐藏态把窗口整体移出屏幕边界（一行像素都不留）；
 * 唤出判定为光标进入停靠边 kPeekPx 条带。把这两条规则抽成静态函数，
 * DockWindow 只负责动画与定时器，逻辑因此可测。
 *
 * @note 坐标均为逻辑像素；隐藏态矩形在屏幕之外，由窗口系统裁剪。
 * @note 隐藏目标必须传**物理屏边界**：传可用区域时，底部停靠会停在任务栏上沿，
 *       而 dock 是置顶窗口，会直接画在任务栏上（表现为「只下沉了一点」）。
 */
#pragma once

#include <QPoint>
#include <QRect>
#include <Qt>
#include <QtGlobal>

namespace my_dock::dock
{
/**
 * @brief 自动隐藏的几何与触发规则；支持四边停靠。
 */
class AutoHide
{
public:
    /// 停靠边触发条带的像素宽度（隐藏后窗口已完全移出屏幕，它只用于唤出判定）。
    static constexpr qint32 kPeekPx = 3;

    /**
     * @brief 显示态与隐藏态的窗口矩形。
     */
    struct Rects
    {
        QRect visible;  ///< 完全显示的矩形
        QRect hidden;   ///< 整体移出屏幕边界的矩形（完全不可见）
    };

    /**
     * @brief 计算显示态与隐藏态矩形。
     * @param visibleRect 完全显示时的窗口矩形（屏幕坐标）。
     * @param screenBounds 所在屏幕的**物理边界**（`QScreen::geometry()`，不是可用区域）。
     * @param edge        dock 停靠的屏幕边。
     * @return 两种状态的矩形；隐藏态整体位于屏幕边界之外。
     */
    static Rects computeRects(const QRect& visibleRect, const QRect& screenBounds, Qt::Edge edge);

    /**
     * @brief 隐藏态矩形：只在边界内保留 kPeekPx。
     * @param visibleRect 完全显示时的窗口矩形（屏幕坐标）。
     * @param screenBounds 所在屏幕的物理边界。
     * @param edge        dock 停靠的屏幕边。
     * @return 探出边界、仅留 kPeekPx 在边界内的矩形。
     * @note 多屏相邻时用：整块移出本屏会落到相邻屏上（置顶窗口不会被裁剪），
     *       此时退回「探出一点」的老策略，至少不会整块出现在隔壁屏。
     */
    static QRect peekHiddenRect(const QRect& visibleRect, const QRect& screenBounds, Qt::Edge edge);

    /**
     * @brief 唤出触发条带（屏幕坐标）。
     * @param screenArea 屏幕的物理边界（`QScreen::geometry()`，不是可用区域）。
     * @param edge       dock 停靠的屏幕边。
     * @return 沿该边的 kPeekPx 宽条带；非法边按底边处理。
     * @note 隐藏态窗口通常整块移出屏幕，用户只能通过这条窄带把 dock 叫回来；
     *       多屏相邻时隐藏态会退回「探出 kPeekPx」的策略（见 peekHiddenRect()），
     *       条带仍覆盖那块露头的像素。shouldReveal() 就是「光标是否落在这条带里」。
     */
    static QRect revealZone(const QRect& screenArea, Qt::Edge edge);

    /**
     * @brief 判断光标是否应触发唤出。
     * @param cursor     全局光标坐标。
     * @param screenArea 屏幕的物理边界（`QScreen::geometry()`，不是可用区域）。
     * @param edge       dock 停靠的屏幕边。
     * @param fullscreenAppFocused 前台是否有铺满该屏的全屏应用（游戏 / 全屏视频 / 幻灯片；
     *                            普通最大化窗口不算）。
     * @return 光标位于停靠边 kPeekPx 条带内、且前台不是全屏应用时返回 true。
     * @note dock 是置顶窗口：前台全屏应用聚焦时自动滑出会直接盖在对方画面上，因此不唤出；
     *       热键 / 菜单等显式唤出不经过本函数，仍然可用。
     */
    static bool shouldReveal(const QPoint& cursor, const QRect& screenArea, Qt::Edge edge,
                             bool fullscreenAppFocused = false);

    /**
     * @brief 判断光标是否仍应「保持 dock 显示」。
     * @param cursor      全局光标坐标。
     * @param visibleRect 完全显示时的窗口矩形（屏幕坐标）。
     * @param screenArea  屏幕的物理边界（`QScreen::geometry()`，不是可用区域）。
     * @param edge        dock 停靠的屏幕边。
     * @return 光标在 @p visibleRect 内、或仍在唤出条带内返回 true。
     * @note @p visibleRect 就是调用方认为「光标压在上面仍算在 dock 上」的那块矩形：
     *       DockWindow 传实时窗口矩形（悬停放大会让它比静止矩形更大）。与唤出条带取并集
     *       是因为条带比 dock 更靠近屏幕边，只看矩形会让「贴边不动」在唤出后被判定成离开、
     *       立刻缩回再唤出，动画会循环播放。
     */
    static bool isInKeepAliveZone(const QPoint& cursor, const QRect& visibleRect,
                                  const QRect& screenArea, Qt::Edge edge);

    /**
     * @brief 按任务栏常态厚度给摆放区域让位（与任务栏当前是否自动隐藏无关）。
     * @param area            摆放区域（通常是 `QScreen::availableGeometry()`）。
     * @param screenBounds    屏幕的物理边界（`QScreen::geometry()`）。
     * @param dockEdge        dock 停靠的边。
     * @param taskbarEdge     任务栏停靠的边。
     * @param taskbarThickness 任务栏常态厚度（逻辑像素，0 表示未知）。
     * @return 让位后的摆放区域；任务栏不在 dock 这条边上、或厚度无效时原样返回。
     * @note 任务栏自动隐藏时可用区域会退回整屏，直接用它会摆在任务栏弹出的位置上；
     *       这里保证这条边至少让出 @p taskbarThickness。任务栏已经占掉可用区域时
     *       （可见任务栏）取两者较大值，不会让两次。
     * @note 让位后已经放不下窗口（区域变空）时返回未让位的 @p area：宁可与任务栏重叠，
     *       也不返回一个空矩形——空区域会让调用方算出空窗口，dock 直接不可见。
     */
    static QRect reserveTaskbar(const QRect& area, const QRect& screenBounds, Qt::Edge dockEdge,
                                Qt::Edge taskbarEdge, qint32 taskbarThickness);
};
}  // namespace my_dock::dock
