/**
 * @file   DockItemActions.cpp
 * @brief  条目列表纯操作的实现。
 */

#include <utility>

#include "core/DockModel.hpp"
#include "core/ItemClassTraits.hpp"
#include "ui/dock/DockItemActions.hpp"

namespace my_dock::ui
{
namespace
{
/**
 * @brief 下标是否落在列表内。
 * @param items 列表。
 * @param index 下标。
 * @return 有效返回 true。
 */
bool isValidIndex(const QList<core::DockItem>& items, qsizetype index)
{
    return index >= 0 && index < items.size();
}
}  // namespace

QList<core::DockItem> DockItemActions::withItemAppended(QList<core::DockItem> items,
                                                        const core::DockItem& item)
{
    items.append(item);
    return items;
}

QList<core::DockItem> DockItemActions::withItemRemoved(QList<core::DockItem> items, qsizetype index,
                                                       bool* restoredDefaults)
{
    if (restoredDefaults != nullptr)
    {
        *restoredDefaults = false;
    }
    if (!isValidIndex(items, index))
    {
        return items;
    }
    items.removeAt(index);
    const bool becameEmpty = items.isEmpty();
    // 删空恢复默认图标集：规则在 core 里，可单测
    items = core::DockModel::withDefaultsIfEmpty(std::move(items));
    if (restoredDefaults != nullptr)
    {
        *restoredDefaults = becameEmpty;
    }
    return items;
}

QList<core::DockItem> DockItemActions::withItemReplaced(QList<core::DockItem> items,
                                                        qsizetype index, const core::DockItem& item)
{
    if (!isValidIndex(items, index))
    {
        return items;
    }
    items[index] = item;
    return items;
}

QList<core::DockItem> DockItemActions::withChildAppended(QList<core::DockItem> items,
                                                         qsizetype index,
                                                         const core::DockChildItem& child)
{
    if (!isValidIndex(items, index) || !core::traitsOf(items.at(index).itemClass).holdsChildren)
    {
        return items;
    }
    items[index].children.append(child);
    return items;
}

QList<core::DockItem> DockItemActions::withChildRemoved(QList<core::DockItem> items,
                                                        qsizetype index, qsizetype childIndex)
{
    if (!isValidIndex(items, index) || !core::traitsOf(items.at(index).itemClass).holdsChildren)
    {
        return items;
    }
    QList<core::DockChildItem>& children = items[index].children;
    if (childIndex < 0 || childIndex >= children.size())
    {
        return items;
    }
    children.removeAt(childIndex);
    return items;
}
}  // namespace my_dock::ui
