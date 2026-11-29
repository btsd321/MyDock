/**
 * @file   DockItemActions.hpp
 * @brief  条目列表的纯操作：追加、删除、替换、子条目增删。
 *
 * @details
 * 这些操作原先零散写在 `DockWindow` 的各个槽里（`items.append(...)` / `items.removeAt(...)`
 * 再 `applyItems()`），边界条件——下标越界、删空后恢复默认图标集、子条目下标——只能靠
 * GUI 用例间接触发。抽成纯函数后：
 * - 每个操作拿到「旧列表 + 参数」返回新列表，不碰 QWidget、不落盘；
 * - 越界一律原样返回（不抛、不猜），删空恢复默认由 `withItemRemoved()` 统一负责；
 * - 可在纯逻辑用例里逐条钉住。
 *
 * @note 落盘与重排仍由窗口的 `applyItems()` 负责；这里只管「列表变成什么样」。
 */

#pragma once

#include <QList>
#include <QtGlobal>

#include "core/DockItem.hpp"

namespace my_dock::ui
{
/**
 * @brief 条目列表的纯操作集合。
 */
class DockItemActions
{
public:
    /**
     * @brief 追加一个条目。
     * @param items 原列表。
     * @param item 新条目。
     * @return 追加后的列表。
     */
    static QList<core::DockItem> withItemAppended(QList<core::DockItem> items,
                                                  const core::DockItem& item);

    /**
     * @brief 删除一个条目。
     * @param items 原列表。
     * @param index 待删下标。
     * @param restoredDefaults 可选出参：是否因删空而恢复了默认图标集。
     * @return 删除后的列表；下标越界时原样返回。
     * @note 删空时恢复默认图标集（与 dock 的既有约定一致）。
     */
    static QList<core::DockItem> withItemRemoved(QList<core::DockItem> items, qsizetype index,
                                                 bool* restoredDefaults = nullptr);

    /**
     * @brief 替换一个条目。
     * @param items 原列表。
     * @param index 下标。
     * @param item 新内容（id 由调用方保证不变）。
     * @return 替换后的列表；下标越界时原样返回。
     */
    static QList<core::DockItem> withItemReplaced(QList<core::DockItem> items, qsizetype index,
                                                  const core::DockItem& item);

    /**
     * @brief 给文件夹条目追加一个子条目。
     * @param items 原列表。
     * @param index 文件夹条目下标。
     * @param child 子条目。
     * @return 追加后的列表；下标越界或目标不是 Folder 时原样返回。
     */
    static QList<core::DockItem> withChildAppended(QList<core::DockItem> items, qsizetype index,
                                                   const core::DockChildItem& child);

    /**
     * @brief 删除文件夹条目的第 N 个子条目。
     * @param items 原列表。
     * @param index 文件夹条目下标。
     * @param childIndex 子条目下标。
     * @return 删除后的列表；任一下标越界或目标不是 Folder 时原样返回。
     */
    static QList<core::DockItem> withChildRemoved(QList<core::DockItem> items, qsizetype index,
                                                  qsizetype childIndex);
};
}  // namespace my_dock::ui
