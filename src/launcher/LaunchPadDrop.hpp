/**
 * @file   LaunchPadDrop.hpp
 * @brief  把外部拖入的路径转成启动台用户条目。
 *
 * @details
 * 启动台的「拖入」与 dock 的「拖入」共用同一套类别判定（`core::DroppedPath`，由 win 层的
 * `describeDroppedPath()` 解析出来），区别只在落哪个模型：dock 落 `core::DockItem` /
 * `DockChildItem`，启动台落 `launcher::LaunchPadItem`。本文件只做字段映射，不做校验，
 * 让「拖进来该不该收」由调用方（窗口层）决定。
 *
 * @note 纯 QtCore，不引入 Widgets / Win32。
 */

#pragma once

#include "core/DroppedPath.hpp"
#include "launcher/LaunchPadItem.hpp"

namespace my_dock::launcher
{
/**
 * @brief 把拖入路径转成启动台用户条目。
 * @param dropped 已解析的拖入路径。
 * @return 填好 name / target 的条目；id 为空、iconPath 为空、iconIndex 为 -1、order 为 0。
 *
 * @details
 * - `name` / `target` 直接取拖入描述；目录也允许：启动台条目只要求 target 非空，
 *   目录会由窗口层的启动动作交给资源管理器打开。
 * - `id` 留空、`order` 只是占位：`LaunchPadItems::addItem()` 会
 *   补一个不与现有条目冲突的 8 位 UUID 片段，并把 order 改成「当前最大槽位 + 1」
 *   （入参的 order 被忽略），因此这里不需要也不应该自己算位置。
 * - `iconPath` 留空表示「按 target 取图标」，用户之后可以在图标设置里改成其它图标。
 */
LaunchPadItem makeLaunchPadItemFromDropped(const core::DroppedPath& dropped);
}  // namespace my_dock::launcher
