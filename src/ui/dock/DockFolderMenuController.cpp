/**
 * @file   DockFolderMenuController.cpp
 * @brief  DockFolderMenuController 的实现：列表菜单的展开 / 收起、子条目命令与状态回调。
 *
 * @note 只在 GUI 线程调用：弹出菜单、对话框与子菜单 `exec()` 都要求 GUI 线程。
 */
#include <QAction>
#include <QCoreApplication>
#include <QCursor>
#include <QLoggingCategory>
#include <QMenu>
#include <QObject>
#include <QPoint>
#include <QWidget>
#include <utility>

#include "core/DockModel.hpp"
#include "render/SkinManager.hpp"
#include "ui/common/ExplorerReveal.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/dialogs/FolderEditDialog.hpp"
#include "ui/dock/DockFolderMenuController.hpp"
#include "ui/dock/DockVisibilityController.hpp"

Q_DECLARE_LOGGING_CATEGORY(lcDock)

namespace my_dock::ui
{
namespace
{
/**
 * @brief 用户可见文案的翻译入口。
 * @param sourceText 中文源串。
 * @return 翻译后的文本；没有装载翻译时原样返回。
 * @note 翻译上下文沿用 `DockWindow`：这些命令由 dock 主窗口触发，换上下文会让已装载的
 *       翻译目录失效。
 */
QString dockTr(const char* sourceText)
{
    return QCoreApplication::translate("DockWindow", sourceText);
}

/**
 * @brief 按 id 在子条目列表里查下标。
 * @param children 子条目列表。
 * @param id 子条目 id；空串直接返回 -1。
 * @return 下标；找不到返回 -1。
 * @note 列表菜单只带子条目 id：菜单打开期间子条目可能被增删或重排，下标会指错条目。
 */
qsizetype childIndexById(const QList<core::DockChildItem>& children, const QString& id)
{
    if (id.isEmpty())
    {
        return -1;
    }
    for (qsizetype i = 0; i < children.size(); ++i)
    {
        if (children.at(i).id == id)
        {
            return i;
        }
    }
    return -1;
}

}  // namespace

/**
 * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
 * @param context 协作者集合。
 */
DockFolderMenuController::DockFolderMenuController(Context context) : m_context(context)
{
}

/**
 * @brief 注入窗口动作回调（构造后设置一次）。
 * @param callbacks 回调集合。
 */
void DockFolderMenuController::setCallbacks(Callbacks callbacks)
{
    m_callbacks = std::move(callbacks);
}

/**
 * @brief 打开 / 收起 Folder 条目对应的列表菜单。
 * @param item Folder 条目。
 * @param index 条目在主列表中的下标，用于定位弹出锚点。
 * @note 开关语义：该条目的菜单已经开着时再点一次 = 收起并退出「选择状态」。
 * @note children 为空时退回打开 target（旧配置），空菜单则进入「添加子条目」。
 */
void DockFolderMenuController::openFolderEntry(const core::DockItem& item, qsizetype index)
{
    // 再点一次同一个列表菜单图标 = 退出「选择状态」并收起列表（开关语义）
    if (m_context.folderMenu != nullptr && m_context.folderMenuId == item.id)
    {
        m_callbacks.closeFolderMenu();
        return;
    }

    // children 为空时退回直接打开 target（旧配置 / 子项全部无效），不创建菜单
    if (item.children.isEmpty())
    {
        if (!item.target.isEmpty())
        {
            qCInfo(lcDock) << "folder fallback launch" << item.name;
            m_callbacks.openTarget(item);
        }
        else
        {
            // 空列表菜单（应用中心添加的「列表菜单」）：直接进入「添加子条目」，
            // 否则点击没有任何反应
            addChildItem(index);
        }
        return;
    }

    // 进入「选择状态」前先把放大瞬间收回静止：图标位置固定后，菜单锚点不会再随光标漂，
    // 用户也能稳稳点到别的图标（放大被 magnifyBlocked() 挡住，指针移动不会把它拉起来）
    m_callbacks.freezeMagnify();

    // 锚点取**静止版面**里那一格的矩形（放大已归零，frameItemRect 给的就是静止矩形）
    const QRect iconRect = m_callbacks.frameItemRect(index);
    const QRect screenAnchor(m_context.window.mapToGlobal(iconRect.topLeft()), iconRect.size());
    // 整个 dock 的屏幕矩形要交给菜单当保活区：选择状态下指针会停到别的图标上
    const QRect dockRect(m_context.window.mapToGlobal(QPoint(0, 0)), m_context.window.size());

    if (m_context.folderMenu != nullptr)
    {
        m_context.folderMenu->dismiss();
        delete m_context.folderMenu;
        m_context.folderMenu = nullptr;
    }
    m_context.folderMenu = new FolderMenu(m_context.icons, nullptr);
    // 记下这个菜单对应哪个 Folder（存 id 而不是下标）：菜单打开期间 dock 顶层条目可能
    // 被拖入 / 删除 / 重排，下标会指错条目，落子项时按 id 现查才安全
    m_context.folderMenuId = item.id;
    // 子菜单跟随当前皮肤（面板配色由主 dock 传入，未传时用内置 Default）
    m_context.folderMenu->setSkin(m_context.skin.skin());
    // 子菜单打开期间抑制自动隐藏（与 contextMenuEvent 路径一致）：
    // 这一步由 openAt() 的 stateChanged(true) 在槽里做，见 onFolderMenuStateChanged()
    // 拖入菜单的路径只把路径交回来：追加子项与落盘在 DockWindow::onFolderMenuPathsDropped()
    QObject::connect(m_context.folderMenu, &FolderMenu::childPathsDropped, &m_context.window,
                     [this](const QStringList& paths)
                     {
                         m_callbacks.folderMenuPathsDropped(paths);
                     });
    QObject::connect(m_context.folderMenu, &FolderMenu::closeRequested, &m_context.window,
                     [this]()
                     {
                         m_callbacks.closeFolderMenu();
                     });
    // 「选择状态」由菜单自己的开合信号驱动：进入 / 退出各只有一处，
    // 收起路径再多（Esc / 点外面 / 离开保活区 / 收起列表 / 隐藏 dock）也不会漏恢复
    QObject::connect(m_context.folderMenu, &FolderMenu::stateChanged, &m_context.window,
                     [this](bool active)
                     {
                         onFolderMenuStateChanged(active);
                     });
    // 右键菜单的动作同样只发信号：增删改与落盘都在本类里做
    QObject::connect(m_context.folderMenu, &FolderMenu::childEditRequested, &m_context.window,
                     [this](const QString& childId)
                     {
                         onFolderMenuChildEdit(childId);
                     });
    QObject::connect(m_context.folderMenu, &FolderMenu::childRemoveRequested, &m_context.window,
                     [this](const QString& childId)
                     {
                         onFolderMenuChildRemove(childId);
                     });
    QObject::connect(m_context.folderMenu, &FolderMenu::childMoveRequested, &m_context.window,
                     [this](const QString& childId, qint32 delta)
                     {
                         onFolderMenuChildMove(childId, delta);
                     });
    QObject::connect(m_context.folderMenu, &FolderMenu::childRevealRequested, &m_context.window,
                     [this](const QString& childId)
                     {
                         onFolderMenuChildReveal(childId);
                     });
    QObject::connect(m_context.folderMenu, &FolderMenu::childAddRequested, &m_context.window,
                     [this]()
                     {
                         onFolderMenuChildAdd();
                     });
    // 一次显示多少个图标来自 Dock 设置（默认 5，1–20），超出部分在菜单里滚动
    m_context.folderMenu->setMaxVisibleItems(m_context.model.settings().folderMenuVisibleItems);
    // 弹出方向由 dock 停靠边推导：底边向上、顶边向下、左边向右、右边向左。
    // openAt() 会发 stateChanged(true)：冻结放大与「菜单开着不自动隐藏」都在槽里做
    m_context.folderMenu->openAt(item.children, screenAnchor, m_callbacks.dockEdge(), dockRect);
}

/**
 * @brief 弹出「添加子条目」对话框，成功后写入 dock.json 并刷新。
 * @param folderIndex Folder 条目在主列表中的下标；越界直接返回。
 */
void DockFolderMenuController::addChildItem(qsizetype folderIndex)
{
    if (folderIndex < 0 || folderIndex >= m_context.model.items().size())
    {
        return;
    }

    FolderEditDialog dlg(m_context.icons, m_context.skin.skin(), &m_context.window, nullptr);
    if (dlg.exec() != QDialog::Accepted)
    {
        return;
    }
    const core::DockChildItem child = dlg.result();
    if (child.id.isEmpty())
    {
        // 对话框填写不完整（非 Separator 时名称或目标为空）
        return;
    }

    QList<core::DockItem> items = m_context.model.items();
    items[folderIndex].children.append(child);
    m_context.model.setItems(items);
    m_callbacks.saveItems();
    m_context.window.update();
    // 列表菜单可能正开着这个 Folder：把新子项推给它，否则旧列表还能点到缺项的条目
    refreshFolderMenu(folderIndex);
    qCInfo(lcDock) << "child item added to folder" << items.at(folderIndex).id << ":" << child.name;
}

/**
 * @brief 弹出「删除子条目」子菜单，选中后写入 dock.json 并刷新。
 * @param folderIndex Folder 条目在主列表中的下标；越界或没有子项时直接返回。
 */
void DockFolderMenuController::removeChildItem(qsizetype folderIndex)
{
    if (folderIndex < 0 || folderIndex >= m_context.model.items().size())
    {
        return;
    }

    const core::DockItem& folder = m_context.model.items().at(folderIndex);
    if (folder.children.isEmpty())
    {
        return;
    }

    QMenu submenu(&m_context.window);
    for (qsizetype i = 0; i < folder.children.size(); ++i)
    {
        const core::DockChildItem& child = folder.children.at(i);
        const QString label =
            child.itemClass == core::ItemClass::Separator ? dockTr("— 分隔线 —") : child.name;
        QAction* action = submenu.addAction(label);
        QObject::connect(
            action, &QAction::triggered, &m_context.window,
            [this, folderIndex, i]()
            {
                QList<core::DockItem> items = m_context.model.items();
                if (folderIndex < items.size() && i < items[folderIndex].children.size())
                {
                    const QString childName = items[folderIndex].children.at(i).name;
                    items[folderIndex].children.removeAt(i);
                    m_context.model.setItems(items);
                    m_callbacks.saveItems();
                    m_context.window.update();
                    // 列表菜单可能正开着这个 Folder：推新子项（删空时菜单会自己收起）
                    refreshFolderMenu(folderIndex);
                    qCInfo(lcDock) << "child item removed:" << childName;
                }
            });
    }
    submenu.exec(QCursor::pos());
}

/**
 * @brief 把某个 Folder 的最新子列表推给打开中的列表菜单。
 * @param folderIndex Folder 在主列表中的下标。
 * @note 菜单必须还属于这个 Folder（按 id 比对）：菜单打开期间顶层条目可能被插入 / 删除 / 重排。
 */
void DockFolderMenuController::refreshFolderMenu(qsizetype folderIndex)
{
    if (m_context.folderMenu == nullptr || folderIndex < 0 ||
        folderIndex >= m_context.model.items().size())
    {
        return;
    }
    // 菜单必须还属于这个 Folder：菜单打开期间顶层条目可能被插入 / 删除 / 重排，
    // 旧下标现在可能指向别的 Folder，把它的子项推进来会让菜单显示错内容
    if (m_context.model.items().at(folderIndex).id != m_context.folderMenuId)
    {
        return;
    }
    // 子项清空时**不在这里**同步收起：本函数的调用点可能正处在 QMenu 动作回调里，
    // 而那个 QMenu 是 FolderMenu 的子对象，同步 deleteLater 会在 exec() 栈上析构它。
    // 交给 FolderMenu::refresh() 自己 dismiss + 排队发 closeRequested（下一轮事件循环再删）
    m_context.folderMenu->refresh(m_context.model.items().at(folderIndex).children);
}

/**
 * @brief 列表菜单显示状态变化：进入 / 退出「选择状态」。
 * @param active true 表示菜单刚展开，false 表示已收起。
 * @note 进入：放大瞬间归零（图标位置固定、菜单锚点不漂）、取消待执行的隐藏、
 *       通知可见性控制器「菜单开着不自动隐藏」。
 * @note 退出：恢复自动隐藏；指针已不在 dock 上就重新排一次隐藏，放大强度留在 0，
 *       等下一次鼠标移动重新拉起。
 */
void DockFolderMenuController::onFolderMenuStateChanged(bool active)
{
    if (active)
    {
        // 进入选择状态：图标位置固定（放大归零）、dock 留在屏幕上
        m_callbacks.freezeMagnify();
        m_context.visibility.cancelHide();
        m_context.visibility.setFolderMenuOpen(true);
        return;
    }
    // 退出选择状态：恢复自动隐藏
    m_context.visibility.setFolderMenuOpen(false);
    if (!m_callbacks.cursorOverDock())
    {
        m_callbacks.scheduleHide();
    }
    // 放大不在这里立刻拉回：弹簧的光标还停在锚点图标上（菜单开着期间鼠标移动不更新它），
    // 直接恢复会让版面围绕旧位置重排，紧接着这次按下 / 松手的命中就会错位。
    // 把强度留在 0，下一次鼠标移动由鼠标事件重新拉起（用户本来就在动鼠标）
    m_callbacks.resetMagnify();
}

/**
 * @brief 列表菜单「添加子条目…」：弹出子条目编辑器，保存后刷新菜单。
 */
void DockFolderMenuController::onFolderMenuChildAdd()
{
    const qsizetype folderIndex = m_callbacks.itemIndexById(m_context.folderMenuId);
    if (folderIndex < 0)
    {
        // 目标 Folder 已经不在了：收掉菜单，别在空气上加子项
        m_callbacks.closeFolderMenu();
        return;
    }
    // 与 dock 右键的「添加子条目…」走同一份实现（对话框、落库、刷新都只写一次）
    addChildItem(folderIndex);
}

/**
 * @brief 列表菜单「图标设置…」：按子条目 id 打开子条目编辑器。
 * @param childId 子条目 id。
 */
void DockFolderMenuController::onFolderMenuChildEdit(const QString& childId)
{
    const qsizetype folderIndex = m_callbacks.itemIndexById(m_context.folderMenuId);
    const qsizetype childIndex =
        folderIndex >= 0 ? childIndexById(m_context.model.items().at(folderIndex).children, childId)
                         : -1;
    if (folderIndex < 0 || childIndex < 0)
    {
        m_callbacks.closeFolderMenu();
        return;
    }
    const QList<core::DockItem> items = m_context.model.items();
    const core::DockChildItem existing = items.at(folderIndex).children.at(childIndex);
    FolderEditDialog dlg(m_context.icons, m_context.skin.skin(), &m_context.window, &existing);
    if (dlg.exec() != QDialog::Accepted)
    {
        return;
    }
    const core::DockChildItem updated = dlg.result();
    if (updated.id.isEmpty())
    {
        return;
    }
    QList<core::DockItem> edited = m_context.model.items();
    edited[folderIndex].children[childIndex] = updated;
    m_context.model.setItems(edited);
    m_callbacks.saveItems();
    m_context.window.update();
    refreshFolderMenu(folderIndex);
    qCInfo(lcDock) << "child item edited from list menu:" << updated.name;
}

/**
 * @brief 列表菜单「删除子条目」。
 * @param childId 子条目 id。
 */
void DockFolderMenuController::onFolderMenuChildRemove(const QString& childId)
{
    const qsizetype folderIndex = m_callbacks.itemIndexById(m_context.folderMenuId);
    const qsizetype childIndex =
        folderIndex >= 0 ? childIndexById(m_context.model.items().at(folderIndex).children, childId)
                         : -1;
    if (folderIndex < 0 || childIndex < 0)
    {
        m_callbacks.closeFolderMenu();
        return;
    }
    QList<core::DockItem> items = m_context.model.items();
    const QString removed = items[folderIndex].children.at(childIndex).name;
    items[folderIndex].children.removeAt(childIndex);
    m_context.model.setItems(items);
    m_callbacks.saveItems();
    m_context.window.update();
    refreshFolderMenu(folderIndex);
    qCInfo(lcDock) << "child item removed from list menu:" << removed;
}

/**
 * @brief 列表菜单「上移 / 下移」。
 * @param childId 子条目 id。
 * @param delta -1 上移、+1 下移。
 */
void DockFolderMenuController::onFolderMenuChildMove(const QString& childId, qint32 delta)
{
    const qsizetype folderIndex = m_callbacks.itemIndexById(m_context.folderMenuId);
    const qsizetype childIndex =
        folderIndex >= 0 ? childIndexById(m_context.model.items().at(folderIndex).children, childId)
                         : -1;
    QList<core::DockItem> items = m_context.model.items();
    if (folderIndex < 0 || childIndex < 0)
    {
        m_callbacks.closeFolderMenu();
        return;
    }
    const qsizetype target = childIndex + delta;
    if (delta == 0 || target < 0 || target >= items.at(folderIndex).children.size())
    {
        return;
    }
    items[folderIndex].children.move(childIndex, target);
    m_context.model.setItems(items);
    m_callbacks.saveItems();
    m_context.window.update();
    refreshFolderMenu(folderIndex);
}

/**
 * @brief 列表菜单「打开文件位置」。
 * @param childId 子条目 id。
 */
void DockFolderMenuController::onFolderMenuChildReveal(const QString& childId)
{
    const qsizetype folderIndex = m_callbacks.itemIndexById(m_context.folderMenuId);
    const qsizetype childIndex =
        folderIndex >= 0 ? childIndexById(m_context.model.items().at(folderIndex).children, childId)
                         : -1;
    if (folderIndex < 0 || childIndex < 0)
    {
        return;
    }
    const QString target = m_context.model.items().at(folderIndex).children.at(childIndex).target;
    // 「打开文件位置」只有一份实现（与启动台右键共用），判据与非本地路径的处理都在那里
    if (!revealInExplorer(target))
    {
        qCWarning(lcDock) << "reveal failed:" << target;
    }
}

}  // namespace my_dock::ui
