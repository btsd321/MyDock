/**
 * @file   DockMenuBuilder.hpp
 * @brief  按「动作表」生成右键菜单：可见性来自 `DockAction`，文案/图标/触发由调用方提供。
 *
 * @details
 * 拆开的两件事：
 * - **哪些动作**：`dockActionSpecs()` + `visibleDockActions()`（纯逻辑，可无 GUI 单测）；
 * - **长什么样、点了做什么**：`DockActionRenderer` 里的三个回调（`DockWindow` 提供）。
 *
 * 这样新增菜单项只改动作表与枚举；菜单构造不再散落 if 分支，也能在用例里断言
 * 「给定上下文生成哪些动作」而不必弹真菜单。
 */

#pragma once

#include <QIcon>
#include <QString>
#include <functional>

#include "ui/dock/DockAction.hpp"

class QMenu;

namespace my_dock::ui
{
/**
 * @brief 一个动作的呈现与行为。
 * @note 三个回调都按 `DockActionId` 分派：`text` 必填，`icon` 可空（无图标），
 *       `trigger` 必填（缺了就是点了没反应，构建时断言）。
 */
struct DockActionRenderer
{
    std::function<QString(DockActionId)> text;  ///< 菜单文案（含快捷键后缀）
    std::function<QIcon(DockActionId)> icon;    ///< 图标；空函数对象表示不画图标
    std::function<void(DockActionId)> trigger;  ///< 触发行为
};

/**
 * @brief 把可见动作按表顺序填进菜单，并生成「添加图标」子菜单与分隔线。
 * @param menu 目标菜单（调用方已套好样式与窗口标志）。
 * @param context 当前上下文（命中条目、回收站状态等）。
 * @param renderer 文案 / 图标 / 触发的提供者。
 * @note 每个 QAction 都写入 `data = static_cast<int>(DockActionId)`，供用例断言与
 *       后续「按 id 查找菜单项」的逻辑使用。
 */
void buildDockMenu(QMenu& menu, const DockActionContext& context,
                   const DockActionRenderer& renderer);
}  // namespace my_dock::ui
