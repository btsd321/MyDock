/**
 * @file   DockWindowFolderMenu.cpp
 * @brief   DockWindow 的文件夹菜单回调：子条目增删改、移动与刷新。
 *
 * @note 与 `DockWindowSystem.cpp` 同属 DockWindow 的系统动作职责，按子职责再分文件：
 *       窗口自身状态仍由 `DockWindow` 持有，这里只放方法实现。
 */
#include <QAction>
#include <QCursor>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>
#include <array>
#include <optional>
#include <utility>

#include "core/ItemClassTraits.hpp"
#include "core/LaunchTarget.hpp"
#include "core/PathText.hpp"
#include "dock/MagnifyFrame.hpp"
#include "ui/common/ExplorerReveal.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/dialogs/AppCenterDialog.hpp"
#include "ui/dialogs/FolderEditDialog.hpp"
#include "ui/dock/DockItemActions.hpp"
#include "ui/dock/DockWindow.hpp"
#include "ui/dock/ModalScope.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "win/input/StartMenu.hpp"
#include "win/shell/AppLaunch.hpp"
#include "win/shell/DesktopIconsGuard.hpp"
#include "win/shell/RecycleBin.hpp"
#include "win/shell/Shortcut.hpp"
#include "win/system/AutoStart.hpp"
#include "win/system/InstallerOptions.hpp"
#include "win/system/PowerActions.hpp"

// clang-format off
// windows.h 只用来取会话号（ProcessIdToSessionId），桌面图标标记要按登录会话隔离
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace my_dock::ui
{
namespace
{
/**
 * @brief 按 id 在子条目列表里查下标。
 * @param children 子条目列表。
 * @param id 子条目 id。
 * @return 下标；找不到返回 -1。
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

void DockWindow::onFolderMenuStateChanged(bool active)
{
    if (active)
    {
        // 进入选择状态：图标位置固定（放大归零）、dock 留在屏幕上
        freezeMagnify();
        cancelHide();
        m_visibility.setFolderMenuOpen(true);
        return;
    }
    // 退出选择状态：恢复自动隐藏
    m_visibility.setFolderMenuOpen(false);
    if (!cursorOverDock())
    {
        scheduleHide();
    }
    // 放大不在这里立刻拉回：弹簧的光标还停在锚点图标上（菜单开着期间 mouseMoveEvent
    // 不更新它），直接恢复会让版面围绕旧位置重排，紧接着这次按下 / 松手的命中就会错位。
    // 把强度留在 0，下一次鼠标移动由 mouseMoveEvent() 重新拉起（用户本来就在动鼠标）
    m_magnify.setAmount(0.0);
    updateMagnifyFrame();
}

void DockWindow::onFolderMenuChildAdd()
{
    const qsizetype folderIndex = itemIndexById(m_folderMenuId);
    if (folderIndex < 0)
    {
        // 目标 Folder 已经不在了：收掉菜单，别在空气上加子项
        closeFolderMenu();
        return;
    }
    // 与 dock 右键的「添加子条目…」走同一份实现（对话框、落库、刷新都只写一次）
    addChildItem(folderIndex);
}

void DockWindow::onFolderMenuChildEdit(const QString& childId)
{
    const qsizetype folderIndex = itemIndexById(m_folderMenuId);
    const qsizetype childIndex =
        folderIndex >= 0 ? childIndexById(m_model.items().at(folderIndex).children, childId) : -1;
    if (folderIndex < 0 || childIndex < 0)
    {
        closeFolderMenu();
        return;
    }
    const QList<core::DockItem> items = m_model.items();
    const core::DockChildItem existing = items.at(folderIndex).children.at(childIndex);
    FolderEditDialog dlg(m_iconLoader, m_skinManager.skin(), this, &existing);
    if (dlg.exec() != QDialog::Accepted)
    {
        return;
    }
    const core::DockChildItem updated = dlg.result();
    if (updated.id.isEmpty())
    {
        return;
    }
    QList<core::DockItem> edited = m_model.items();
    edited[folderIndex].children[childIndex] = updated;
    m_model.setItems(edited);
    saveItems();
    update();
    refreshFolderMenu(folderIndex);
    qCInfo(lcDock) << "child item edited from list menu:" << updated.name;
}

void DockWindow::onFolderMenuChildRemove(const QString& childId)
{
    const qsizetype folderIndex = itemIndexById(m_folderMenuId);
    const qsizetype childIndex =
        folderIndex >= 0 ? childIndexById(m_model.items().at(folderIndex).children, childId) : -1;
    if (folderIndex < 0 || childIndex < 0)
    {
        closeFolderMenu();
        return;
    }
    QList<core::DockItem> items = m_model.items();
    const QString removed = items[folderIndex].children.at(childIndex).name;
    items[folderIndex].children.removeAt(childIndex);
    m_model.setItems(items);
    saveItems();
    update();
    refreshFolderMenu(folderIndex);
    qCInfo(lcDock) << "child item removed from list menu:" << removed;
}

void DockWindow::onFolderMenuChildMove(const QString& childId, qint32 delta)
{
    const qsizetype folderIndex = itemIndexById(m_folderMenuId);
    const qsizetype childIndex =
        folderIndex >= 0 ? childIndexById(m_model.items().at(folderIndex).children, childId) : -1;
    QList<core::DockItem> items = m_model.items();
    if (folderIndex < 0 || childIndex < 0)
    {
        closeFolderMenu();
        return;
    }
    const qsizetype target = childIndex + delta;
    if (delta == 0 || target < 0 || target >= items.at(folderIndex).children.size())
    {
        return;
    }
    items[folderIndex].children.move(childIndex, target);
    m_model.setItems(items);
    saveItems();
    update();
    refreshFolderMenu(folderIndex);
}

void DockWindow::onFolderMenuChildReveal(const QString& childId)
{
    const qsizetype folderIndex = itemIndexById(m_folderMenuId);
    const qsizetype childIndex =
        folderIndex >= 0 ? childIndexById(m_model.items().at(folderIndex).children, childId) : -1;
    if (folderIndex < 0 || childIndex < 0)
    {
        return;
    }
    const QString target = m_model.items().at(folderIndex).children.at(childIndex).target;
    // 「打开文件位置」只有一份实现（与启动台右键共用），判据与非本地路径的处理都在那里
    if (!revealInExplorer(target))
    {
        qCWarning(lcDock) << "reveal failed:" << target;
    }
}

void DockWindow::refreshFolderMenu(qsizetype folderIndex)
{
    if (m_folderMenu == nullptr || folderIndex < 0 || folderIndex >= itemCount())
    {
        return;
    }
    // 菜单必须还属于这个 Folder：菜单打开期间顶层条目可能被插入 / 删除 / 重排，
    // 旧下标现在可能指向别的 Folder，把它的子项推进来会让菜单显示错内容
    if (m_model.items().at(folderIndex).id != m_folderMenuId)
    {
        return;
    }
    // 子项清空时**不在这里**同步收起：本函数的调用点可能正处在 QMenu 动作回调里，
    // 而那个 QMenu 是 FolderMenu 的子对象，同步 deleteLater 会在 exec() 栈上析构它。
    // 交给 FolderMenu::refresh() 自己 dismiss + 排队发 closeRequested（下一轮事件循环再删）
    m_folderMenu->refresh(m_model.items().at(folderIndex).children);
}

}  // namespace my_dock::ui
