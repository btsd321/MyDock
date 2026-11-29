/**
 * @file   DockAction.cpp
 * @brief  右键菜单动作表的求值实现。
 */

#include <QStringLiteral>

#include "core/DockItem.hpp"
#include "ui/dock/DockAction.hpp"

namespace my_dock::ui
{
namespace
{
/**
 * @brief 判断命中条目是否属于给定类型之一。
 * @param context 当前上下文。
 * @param itemClass 目标类型。
 * @return 命中且类型相同返回 true。
 */
bool hasClass(const DockActionContext& context, core::ItemClass itemClass)
{
    return context.hasItem() && context.item->itemClass == itemClass;
}

}  // namespace

const QList<DockActionId>& dockAddIconChildren()
{
    static const QList<DockActionId> children = {DockActionId::AddCustomFile,
                                                 DockActionId::AddFolder, DockActionId::AppCenter};
    return children;
}

bool DockActionContext::isEmptyFolder() const
{
    return hasClass(*this, core::ItemClass::Folder) && item->target.isEmpty() &&
           item->children.isEmpty();
}

bool DockActionContext::hasChildren() const
{
    return hasItem() && !item->children.isEmpty();
}

core::ItemClassTraits DockActionContext::traits() const
{
    return core::traitsOf(hasItem() ? item->itemClass : core::ItemClass::App);
}

bool DockActionContext::isEditableClass() const
{
    return hasClass(*this, core::ItemClass::App) || hasClass(*this, core::ItemClass::Url) ||
           hasClass(*this, core::ItemClass::Folder);
}

const QList<DockActionSpec>& dockActionSpecs()
{
    // 顺序即菜单顺序；separatorBefore 复现原来的分组（图标组 / Dock 组 / 启动台 / 退出）。
    // 谓词刻意写成「只读上下文」的纯函数：加菜单项时只加一条表项 + 枚举值。
    static const QList<DockActionSpec> specs = {
        // ---- 图标组：只有命中条目时出现 ----
        {DockActionId::Open, false,
         [](const DockActionContext& context)
         {
             // 分隔线不可启动；空文件夹菜单的「打开」点了没反应，同样不出现
             return context.hasItem() && context.traits().launchable && !context.isEmptyFolder();
         },
         nullptr},
        {DockActionId::AddIcon, false, nullptr, nullptr},
        {DockActionId::AddCustomFile, false, nullptr, nullptr},
        {DockActionId::AddFolder, false, nullptr, nullptr},
        {DockActionId::AppCenter, false, nullptr, nullptr},
        {DockActionId::DeleteIcon, false,
         [](const DockActionContext& context)
         {
             // 所有条目都可删（删到空会恢复默认图标集），只要求命中
             return context.hasItem();
         },
         nullptr},
        {DockActionId::IconSettings, false,
         [](const DockActionContext& context)
         {
             // 功能单例隐藏：改目标会把 itemClass 变成 App，入口就永久丢了
             return context.isEditableClass();
         },
         nullptr},
        {DockActionId::EmptyRecycleBin, false,
         [](const DockActionContext& context)
         {
             return hasClass(context, core::ItemClass::Recycle);
         },
         [](const DockActionContext& context)
         {
             // 状态未知时允许点击，交给系统判断
             return !context.recycleBinKnown || context.recycleBinFull;
         }},
        {DockActionId::AddChildItem, false,
         [](const DockActionContext& context)
         {
             return hasClass(context, core::ItemClass::Folder);
         },
         nullptr},
        {DockActionId::RemoveChildItem, false,
         [](const DockActionContext& context)
         {
             return hasClass(context, core::ItemClass::Folder) && context.hasChildren();
         },
         nullptr},
        // ---- Dock 组 ----
        {DockActionId::DockSettings, true, nullptr, nullptr},
        {DockActionId::HideDock, false, nullptr, nullptr},
        // ---- 启动台 ----
        {DockActionId::LaunchPad, true, nullptr, nullptr},
        // ---- 退出 ----
        {DockActionId::Quit, true, nullptr, nullptr},
    };
    return specs;
}

const DockActionSpec* findDockActionSpec(DockActionId id)
{
    for (const DockActionSpec& spec : dockActionSpecs())
    {
        if (spec.id == id)
        {
            return &spec;
        }
    }
    return nullptr;
}

bool isDockActionVisible(DockActionId id, const DockActionContext& context)
{
    // 子菜单项永远不出现在主菜单序列里；其余动作按表求值，表里没有的一律不可见
    if (dockAddIconChildren().contains(id))
    {
        return false;
    }
    const DockActionSpec* spec = findDockActionSpec(id);
    if (spec == nullptr)
    {
        return false;
    }
    return spec->visible ? spec->visible(context) : true;
}

bool isDockActionEnabled(DockActionId id, const DockActionContext& context)
{
    const DockActionSpec* spec = findDockActionSpec(id);
    if (spec == nullptr)
    {
        return false;
    }
    return spec->enabled ? spec->enabled(context) : true;
}

QList<DockActionId> visibleDockActions(const DockActionContext& context)
{
    QList<DockActionId> actions;
    for (const DockActionSpec& spec : dockActionSpecs())
    {
        if (dockAddIconChildren().contains(spec.id))
        {
            continue;
        }
        if (spec.visible && !spec.visible(context))
        {
            continue;
        }
        actions.append(spec.id);
    }
    return actions;
}
QString dockActionName(DockActionId id)
{
    switch (id)
    {
        case DockActionId::Open:
            return QStringLiteral("Open");
        case DockActionId::AddIcon:
            return QStringLiteral("AddIcon");
        case DockActionId::AddCustomFile:
            return QStringLiteral("AddCustomFile");
        case DockActionId::AddFolder:
            return QStringLiteral("AddFolder");
        case DockActionId::AppCenter:
            return QStringLiteral("AppCenter");
        case DockActionId::DeleteIcon:
            return QStringLiteral("DeleteIcon");
        case DockActionId::IconSettings:
            return QStringLiteral("IconSettings");
        case DockActionId::EmptyRecycleBin:
            return QStringLiteral("EmptyRecycleBin");
        case DockActionId::AddChildItem:
            return QStringLiteral("AddChildItem");
        case DockActionId::RemoveChildItem:
            return QStringLiteral("RemoveChildItem");
        case DockActionId::DockSettings:
            return QStringLiteral("DockSettings");
        case DockActionId::HideDock:
            return QStringLiteral("HideDock");
        case DockActionId::LaunchPad:
            return QStringLiteral("LaunchPad");
        case DockActionId::Quit:
            return QStringLiteral("Quit");
        case DockActionId::Count:
            break;
    }
    return QStringLiteral("Unknown");
}
}  // namespace my_dock::ui
