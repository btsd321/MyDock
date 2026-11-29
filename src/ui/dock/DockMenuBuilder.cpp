/**
 * @file   DockMenuBuilder.cpp
 * @brief  动作表 → QMenu 的构造实现。
 */

#include <QAction>
#include <QMenu>

#include "ui/dock/DockMenuBuilder.hpp"

namespace my_dock::ui
{
namespace
{
/**
 * @brief 建一个动作：写 data、接 triggered，并按需挂图标。
 * @param menu 目标菜单（父对象，负责回收）。
 * @param id 动作标识。
 * @param renderer 呈现与行为。
 * @return 新建的动作。
 * @note 渲染回调缺失视为编程错误：文案为空或点了没反应的菜单项对用户毫无意义，
 *       因此用断言挡在开发期，而不是生成一个隐形条目。
 */
QAction* addMenuAction(QMenu& menu, DockActionId id, const DockActionRenderer& renderer)
{
    Q_ASSERT(renderer.text != nullptr);
    Q_ASSERT(renderer.trigger != nullptr);
    const QString text = renderer.text(id);
    QAction* action =
        renderer.icon ? menu.addAction(renderer.icon(id), text) : menu.addAction(text);
    action->setData(static_cast<qint32>(id));
    const std::function<void(DockActionId)> trigger = renderer.trigger;
    if (trigger)
    {
        QObject::connect(action, &QAction::triggered, action,
                         [id, trigger]()
                         {
                             trigger(id);
                         });
    }
    return action;
}

/**
 * @brief 建「添加图标」子菜单（父项 + 子项）。
 * @param menu 主菜单。
 * @param renderer 呈现与行为。
 * @return 父项动作；子菜单已挂到 `setMenu()`。
 */
QAction* addAddIconSubmenu(QMenu& menu, const DockActionRenderer& renderer)
{
    auto* submenu = new QMenu(&menu);
    const QString text = renderer.text(DockActionId::AddIcon);
    QAction* parent = renderer.icon ? menu.addAction(renderer.icon(DockActionId::AddIcon), text)
                                    : menu.addAction(text);
    parent->setData(static_cast<qint32>(DockActionId::AddIcon));
    parent->setMenu(submenu);
    for (const DockActionId child : dockAddIconChildren())
    {
        addMenuAction(*submenu, child, renderer);
    }
    return parent;
}
}  // namespace

void buildDockMenu(QMenu& menu, const DockActionContext& context,
                   const DockActionRenderer& renderer)
{
    for (const DockActionId id : visibleDockActions(context))
    {
        if (id == DockActionId::AddIcon)
        {
            addAddIconSubmenu(menu, renderer);
            continue;
        }
        const DockActionSpec* spec = findDockActionSpec(id);
        if (spec != nullptr && spec->separatorBefore && !menu.actions().isEmpty())
        {
            menu.addSeparator();
        }
        QAction* action = addMenuAction(menu, id, renderer);
        action->setEnabled(isDockActionEnabled(id, context));
    }
}
}  // namespace my_dock::ui
