/**
 * @file   LaunchPadDrop.cpp
 * @brief  拖入路径到启动台条目的字段映射实现。
 *
 * @details
 * 一次填好显示与启动所需字段，归一化（id、order、条数上限、target 非空）全部留给
 * `LaunchPadItems::addItem()`：两处都做归一化会漂移，例如新增上限时只改一处。
 *
 * @note 本文件不访问文件系统；路径存在性由 win::describeDroppedPath() 在入口判定。
 */
#include "launcher/LaunchPadDrop.hpp"

namespace my_dock::launcher
{
LaunchPadItem makeLaunchPadItemFromDropped(const core::DroppedPath& dropped)
{
    LaunchPadItem item;
    item.name = dropped.displayName;
    item.target = dropped.target;
    // iconPath 留空 = 按 target 取图标；iconIndex = -1 = 取默认图标
    item.iconIndex = -1;
    // id 留空：addItem() 会补 8 位 UUID 片段。
    // order 只是占位：addItem() 会覆盖成「当前最大槽位 + 1」，入参值不参与落位
    item.order = 0;
    return item;
}
}  // namespace my_dock::launcher
