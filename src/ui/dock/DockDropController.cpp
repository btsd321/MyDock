/**
 * @file   DockDropController.cpp
 * @brief  落点状态与让位动画的编排实现（契约见头文件）。
 */
#include <algorithm>
#include <utility>

#include "ui/dock/DockDropController.hpp"

namespace my_dock::ui
{
void DockDropController::configure(Hooks hooks)
{
    m_hooks = std::move(hooks);
}

void DockDropController::setExternalDragActive(bool active, bool dragStarted)
{
    m_externalDragActive = active;
    if (m_hooks.externalDragActiveChanged)
    {
        m_hooks.externalDragActiveChanged(active);
    }
    if (!dragStarted)
    {
        return;
    }
    // 拖入开始：上一次拖拽的落点全部作废，让位偏移保留在途值（接着收敛才不会跳）
    m_indicatorActive = false;
    m_insertMode = false;
    m_insertIndex = -1;
    m_folderIndex = -1;
    m_launchpadIndex = -1;
    m_animation.setOpenTarget(false);
}

bool DockDropController::externalDragActive() const
{
    return m_externalDragActive;
}

void DockDropController::setTarget(qsizetype folderIndex, qsizetype insertIndex,
                                   qsizetype launchpadIndex)
{
    const qsizetype count = m_hooks.itemCount ? m_hooks.itemCount() : 0;
    // 三个下标互斥：只有「容器落点」（Folder / 启动台）为负时才是插入模式
    const bool insertMode = folderIndex < 0 && launchpadIndex < 0;
    const qsizetype nextInsert = insertMode ? qBound<qsizetype>(0, insertIndex, count) : -1;
    // -1 是「不是这个容器」的哨兵，**不能**交给 qBound：qBound(0, -1, count-1) 会把它
    // 夹成 0，等于把 index 0 误标成目标（拖到 Folder 会被加进启动台、反之亦然）
    const auto clampContainerTarget = [count](qsizetype value) -> qsizetype
    {
        if (value < 0 || count <= 0)
        {
            return -1;
        }
        return std::min(value, count - 1);
    };
    const qsizetype nextFolder = insertMode ? -1 : clampContainerTarget(folderIndex);
    const qsizetype nextLaunchpad = insertMode ? -1 : clampContainerTarget(launchpadIndex);
    if (m_indicatorActive && m_insertMode == insertMode && m_insertIndex == nextInsert &&
        m_folderIndex == nextFolder && m_launchpadIndex == nextLaunchpad)
    {
        // 同一个落点每帧都会进来：没有变化就不重算偏移、也不重启动画
        return;
    }
    m_insertMode = insertMode;
    m_insertIndex = nextInsert;
    m_folderIndex = nextFolder;
    m_launchpadIndex = nextLaunchpad;
    // 指示器（占位块 / 容器角标）与让位动画只看这个标志：收起指示器时保留落点，
    // 松手落库仍用最后拖动帧的下标
    m_indicatorActive = true;
    m_animation.setOpenTarget(insertMode);
    if (insertMode)
    {
        // 额外槽只在「本次拖拽第一次需要插入位」时展开；之后在 Folder 与插入位之间
        // 来回扫动只更新偏移，窗口几何不变（否则每扫过一次 Folder 都会重算几何 + 预热）
        reserveExtraSlot();
    }
    refreshTargets();
}

void DockDropController::clearIndicator()
{
    m_indicatorActive = false;
    m_animation.setOpenTarget(false);
}

void DockDropController::refreshTargets()
{
    const qsizetype count = m_hooks.itemCount ? m_hooks.itemCount() : 0;
    const qsizetype shiftFrom = (m_indicatorActive && m_insertMode) ? m_insertIndex : -1;
    m_animation.refreshTargets(count, m_hooks.slotStride ? m_hooks.slotStride() : 0.0, shiftFrom);
    m_animation.start();
    if (m_hooks.repaint)
    {
        m_hooks.repaint();
    }
}

void DockDropController::reset()
{
    m_externalDragActive = false;
    if (m_hooks.externalDragActiveChanged)
    {
        m_hooks.externalDragActiveChanged(false);
    }
    m_indicatorActive = false;
    m_insertMode = false;
    m_insertIndex = -1;
    m_folderIndex = -1;
    m_launchpadIndex = -1;
    m_animation.clear();
    // 额外槽在这里只复位数值：几何由调用方按最终条目数统一重算，避免连算两次
    m_extraSlots = 0;
}

bool DockDropController::indicatorActive() const
{
    return m_indicatorActive;
}

bool DockDropController::insertMode() const
{
    return m_insertMode;
}

qsizetype DockDropController::insertIndex() const
{
    return m_insertIndex;
}

qsizetype DockDropController::folderIndex() const
{
    return m_folderIndex;
}

qsizetype DockDropController::launchpadIndex() const
{
    return m_launchpadIndex;
}

qsizetype DockDropController::extraSlots() const
{
    return m_extraSlots;
}

qsizetype DockDropController::badgeIndex() const
{
    // Folder 与启动台共用「高亮环 + ＋」的容器落点提示，两者互斥，取有效的那个即可
    return m_folderIndex >= 0 ? m_folderIndex : m_launchpadIndex;
}

void DockDropController::reserveExtraSlot()
{
    if (m_extraSlots > 0)
    {
        return;
    }
    m_extraSlots = 1;
    if (m_hooks.geometryDirty)
    {
        m_hooks.geometryDirty();
    }
}

void DockDropController::releaseExtraSlot()
{
    if (m_extraSlots == 0)
    {
        return;
    }
    m_extraSlots = 0;
    if (m_hooks.geometryDirty)
    {
        m_hooks.geometryDirty();
    }
}

DockDropAnimation& DockDropController::animation()
{
    return m_animation;
}

const DockDropAnimation& DockDropController::animation() const
{
    return m_animation;
}
}  // namespace my_dock::ui
