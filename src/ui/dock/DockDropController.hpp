/**
 * @file   DockDropController.hpp
 * @brief  外部拖入 / 内部换位的落点状态与让位动画。
 *
 * @details
 * 拖放落点由三部分组成：是否有拖拽在 dock 上、当前落点是哪个容器（Folder / 启动台）
 * 或哪个插入位、为插入位多留的那一格。它们与让位动画一起决定绘制什么、条目让开多少，
 * 因此集中到本类持有；布局几何与重绘通过 `configure()` 注入的回调交给窗口，本类不
 * 直接依赖 `DockWindow`。
 *
 * @note 只依赖 QtCore（`DockDropAnimation` 亦然），可在无 GUI 用例里用假回调驱动。
 */
#pragma once

#include <QtGlobal>
#include <functional>

#include "ui/dock/DockDropAnimation.hpp"

namespace my_dock::ui
{
/**
 * @brief 落点状态与让位动画的持有者。
 */
class DockDropController
{
public:
    /**
     * @brief 窗口侧需要提供的回调。
     */
    struct Hooks
    {
        /// @brief 条目总数。
        std::function<qsizetype()> itemCount;
        /// @brief 一格沿主轴的步进（图标边长 + 间距）。
        std::function<qreal()> slotStride;
        /// @brief 请求重绘一帧。
        std::function<void()> repaint;
        /// @brief 为插入位多留 / 收回一格后重算窗口几何。
        std::function<void()> geometryDirty;
        /// @brief 外部拖拽状态变化（交给自动隐藏状态机判断占用）。
        std::function<void(bool)> externalDragActiveChanged;
    };

    /// @brief 构造未注入回调的控制器：调用 configure() 之后才可用。
    DockDropController() = default;

    /**
     * @brief 注入窗口侧回调（只调用一次，窗口构造时）。
     * @param hooks 回调集合。
     */
    void configure(Hooks hooks);

    /**
     * @brief 切换「有拖拽压在 dock 上」。
     * @param active 是否在拖入。
     * @param dragStarted 仅拖入开始时传 true：清空上一次的落点与指示器并让位位偏移重新起步。
     * @note 拖离与松手传 false：落点要留给随后的落库，清理走 `reset()`。
     */
    void setExternalDragActive(bool active, bool dragStarted);

    /// @brief 是否有拖拽压在 dock 上。
    bool externalDragActive() const;

    /**
     * @brief 设置当前落点。
     * @param folderIndex Folder 落点；-1 表示不是 Folder。
     * @param insertIndex 插入位；仅当两个容器落点都为 -1 时有效，调用方保证非负
     *        （`DockLayout::insertionIndexAt()` 返回 0..条目数），负值会被夹到 0。
     * @param launchpadIndex 启动台落点；-1 表示不是启动台。
     * @note 三个下标互斥：容器落点优先，都不命中才是插入模式。
     * @note 同一个落点反复进来只更新一次动画，不重算几何。
     */
    void setTarget(qsizetype folderIndex, qsizetype insertIndex, qsizetype launchpadIndex = -1);

    /// @brief 收起指示器但**保留落点**（拖离 dock 时，随后的 drop 仍要用最后落点）。
    void clearIndicator();

    /// @brief 按当前落点重算让位目标（拖离 dock 时收敛回原位）。
    void refreshTargets();

    /// @brief 清空全部状态（落点、指示器、额外槽、动画）。
    void reset();

    /// @brief 指示器（占位块 / 容器角标）是否可见。
    bool indicatorActive() const;

    /// @brief 当前是否「在 dock 里插入新图标」。
    bool insertMode() const;

    /// @brief 插入位；非插入模式为 -1。
    qsizetype insertIndex() const;

    /// @brief Folder 落点；没有则为 -1。
    qsizetype folderIndex() const;

    /// @brief 启动台落点；没有则为 -1。
    qsizetype launchpadIndex() const;

    /// @brief 为插入位多留的格数（0 或 1）。
    qsizetype extraSlots() const;

    /// @brief 容器落点的条目下标（Folder 优先，其次启动台）；没有则 -1。
    qsizetype badgeIndex() const;

    /// @brief 为插入位多留一格并重算几何（已经在留时什么都不做）。
    void reserveExtraSlot();

    /// @brief 收回为插入位多留的那一格并重算几何（没留时什么都不做）。
    void releaseExtraSlot();

    /// @brief 让位动画（窗口负责按帧率设置间隔并连接步进槽）。
    DockDropAnimation& animation();

    /// @brief 让位动画（只读）。
    const DockDropAnimation& animation() const;

private:
    Hooks m_hooks;                     ///< 窗口侧回调
    DockDropAnimation m_animation;     ///< 让位动画
    bool m_externalDragActive{false};  ///< 是否有拖拽压在 dock 上
    bool m_indicatorActive{false};     ///< 指示器是否可见
    bool m_insertMode{false};          ///< 是否插入模式
    qsizetype m_insertIndex{-1};       ///< 插入位
    qsizetype m_folderIndex{-1};       ///< Folder 落点
    qsizetype m_launchpadIndex{-1};    ///< 启动台落点
    qsizetype m_extraSlots{0};         ///< 为插入位多留的格数
};
}  // namespace my_dock::ui
