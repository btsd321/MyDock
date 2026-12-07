/**
 * @file   DockWindowSystem.cpp
 * @brief  Dock 的条目操作与系统集成：增删图标、启动目标、回收站、桌面图标、设置入口
 *         与开机自启动对账。
 *
 * @details
 * `DockWindow` 按职责拆成多个编译单元，本文件覆盖「条目 → 动作」这条链路：
 * 自定义添加 / 文件夹快捷方式 / 删除、`launchItem()` 的类型分派与各类型的打开方式、
 * 回收站清空、桌面图标切换、系统设置页入口，以及把 `dock.json` 里的
 * 开机自启动设置对账到注册表（`syncAutoStart()`）。
 *
 * 桌面图标的「由 dock 隐藏」标记按登录会话隔离：dock 读写值名带会话号的标记
 * （`sessionScopedDesktopIconsOps()`），同用户的另一个会话不会清掉本会话的标记；同时维护
 * 一份不带后缀的契约值供卸载自定义动作使用。
 *
 * @note 类型能力（能不能启动、要不要 target）仍然只由 `core/ItemClassTraits.hpp` 决定，
 *       本文件不重复判断，只做「点了做什么」的分派。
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
// clang-format on

namespace my_dock::ui
{
namespace
{
/**
 * @brief 当前进程所在的登录会话号。
 * @return 十进制会话号；`ProcessIdToSessionId` 失败时返回空串。
 */
QString currentSessionNumber()
{
    DWORD session = 0;
    if (::ProcessIdToSessionId(::GetCurrentProcessId(), &session) == FALSE)
    {
        return QString();
    }
    return QString::number(static_cast<qint64>(session));
}

/**
 * @brief 本会话的桌面图标标记值名。
 * @param session 会话号字符串；空串表示取不到会话号。
 * @return `DesktopIconsHiddenByDock-<会话号>`；取不到会话号时返回契约值本身（不做隔离）。
 */
QString sessionDesktopIconsMarkerValueName(const QString& session)
{
    if (session.isEmpty())
    {
        return win::desktopIconsMarkerValueName();
    }
    return win::desktopIconsMarkerValueName() + QLatin1Char('-') + session;
}

/**
 * @brief 在子条目列表里按 id 找下标。
 * @param children 子条目列表。
 * @param id 子条目 id；空串直接返回 -1。
 * @return 下标；找不到返回 -1。
 * @note 列表菜单的动作都带 id 而不是下标：菜单打开期间列表可能被右键增删 / 拖入改过，
 *       下标会漂，id 不会。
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

win::DesktopIconsOps sessionScopedDesktopIconsOps()
{
    const QString session = currentSessionNumber();
    win::DesktopIconsMarkerTarget scoped;
    scoped.valueName = sessionDesktopIconsMarkerValueName(session);
    win::DesktopIconsOps ops = win::systemDesktopIconsOps(scoped);
    if (session.isEmpty())
    {
        // 取不到会话号就没法隔离：直接读写契约值，行为与按会话隔离之前一致
        return ops;
    }

    // 卸载自定义动作只认不带后缀的契约值（它按这个值判断退出前要不要恢复桌面图标），
    // 因此写标记时顺带维护那份镜像；删除时一起删，否则卸载会留下过期标记
    const auto writeScopedMarker = ops.writeMarker;
    ops.writeMarker = [writeScopedMarker](bool set, QString* error)
    {
        if (!writeScopedMarker(set, error))
        {
            return false;
        }
        QString legacyError;
        if (!win::writeDesktopIconsMarker(set, win::DesktopIconsMarkerTarget{}, &legacyError))
        {
            // 会话值已经写好：桌面图标的恢复只依赖它，这里只留痕，不让切换整体报失败
            qCWarning(lcDock).noquote()
                << "sync legacy desktop icons marker failed:" << legacyError;
        }
        return true;
    };
    return ops;
}

void DockWindow::openItem(qsizetype index)
{
    if (index < 0 || index >= itemCount())
    {
        return;
    }
    // 与左键点击同一条分派：Folder 展开子 dock、回收站 / 电源 / 启动台各走原有动作
    launchItem(m_model.items().at(index), index);
}

void DockWindow::addCustomIcon()
{
    const QString startDir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString path =
        QFileDialog::getOpenFileName(this, tr("选择要添加到 Dock 的程序"), startDir,
                                     tr("程序 (*.exe *.EXE *.lnk *.LNK);;所有文件 (*.*)"));
    if (path.isEmpty())
    {
        return;
    }

    const QFileInfo info(path);
    // .lnk 先解析出真实目标再取名：快捷方式文件名往往带「- 快捷方式」后缀
    QString name = info.completeBaseName();
    if (win::isShortcutPath(path))
    {
        const QString resolved = win::resolveShortcutTarget(path);
        if (!resolved.isEmpty())
        {
            name = QFileInfo(resolved).completeBaseName();
        }
    }

    core::DockItem item;
    item.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    item.name = name;
    item.target = core::toUserPath(info.absoluteFilePath());
    // getOpenFileName 只返回文件（选到目录会进入该目录），因此这里一定是 App；
    // 想要文件夹快捷图标请走「添加文件夹」
    item.itemClass = core::ItemClass::App;

    QList<core::DockItem> items = m_model.items();
    items.append(item);
    applyItems(std::move(items), true);
    qCInfo(lcDock) << "icon added:" << item.name << item.target;
}

void DockWindow::addFolderShortcut()
{
    // 文件夹选择框用 Qt 非原生控件（Look in / Directory / Choose 布局）
    QFileDialog dialog(this, tr("请选择一个文件夹"));
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setOption(QFileDialog::ShowDirsOnly, true);
    dialog.setFileMode(QFileDialog::Directory);
    dialog.setLabelText(QFileDialog::Accept, tr("选择"));
    dialog.setLabelText(QFileDialog::Reject, tr("取消"));
    dialog.setDirectory(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }

    const QStringList selected = dialog.selectedFiles();
    if (selected.isEmpty())
    {
        return;
    }
    const QFileInfo info(selected.constFirst());
    if (!info.isDir())
    {
        return;
    }

    // 只记录目录路径、children 留空：点击时走 openFolderEntry() 的空菜单退化路径，
    // 用资源管理器打开该目录（文件夹快捷图标），不扫描目录内容
    core::DockItem item;
    item.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    item.name = info.fileName().isEmpty() ? info.absoluteFilePath() : info.fileName();
    item.target = core::toUserPath(info.absoluteFilePath());
    item.itemClass = core::ItemClass::Folder;

    QList<core::DockItem> items = m_model.items();
    items.append(item);
    applyItems(std::move(items), true);
    qCInfo(lcDock) << "folder shortcut added:" << item.name << item.target;
}

bool DockWindow::isItemDeletable(qsizetype index) const
{
    // 所有 dock 条目都允许删除（用户要求：默认条目也能删）。
    // 唯一例外是越界下标。删到最后一条时会恢复默认图标集，见 deleteItem()
    return index >= 0 && index < itemCount();
}

void DockWindow::deleteItem(qsizetype index)
{
    if (!isItemDeletable(index))
    {
        return;
    }

    // 直接删，不再弹二次确认（用户要求：右键「删除图标」即生效）。
    // 删掉最后一条会恢复默认图标集，所以这里没有"删空后无法恢复"的风险
    // isItemDeletable() 已经保证下标有效，且两行之间没有事件循环，模型不会变
    QList<core::DockItem> items = m_model.items();
    const core::DockItem item = items.at(index);
    // 删掉的正是列表菜单对应的那条：菜单必须一起收起，否则它会带着一个已不存在的 id
    // 一直留着，放大与自动隐藏也就一直不恢复
    if (!m_folderMenuId.isEmpty() && item.id == m_folderMenuId)
    {
        closeFolderMenu();
    }
    // 「删空恢复默认」由 helper 判定并通过出参回传：这里不重复推导规则，只用它选提示文案
    bool restoredDefaults = false;
    items = DockItemActions::withItemRemoved(std::move(items), index, &restoredDefaults);
    if (restoredDefaults)
    {
        qCInfo(lcDock) << "dock emptied by delete, restoring default items";
    }
    applyItems(std::move(items), true);
    qCInfo(lcDock) << "item deleted:" << item.name;
    // 删除是即时生效的：给一条短暂提示，否则「点了没反应」和「删掉了」在视觉上一样
    showTransientHint(restoredDefaults ? tr("已删除最后一项，已恢复默认图标")
                                       : tr("已从 Dock 删除「%1」").arg(item.name));
}

void DockWindow::applyItems(QList<core::DockItem> items, bool iconsChanged)
{
    m_model.setItems(std::move(items));
    saveItems();
    updateScreenGeometry();
    if (iconsChanged)
    {
        warmIconCache();
    }
    update();
}

void DockWindow::openLaunchPad()
{
    // Alt+Q / 菜单项都是切换语义：已经在显示就关掉，避免「只能开不能关」
    if (m_launchPad.isActive())
    {
        m_launchPad.close();
        return;
    }
    // 打开启动台期间不允许 dock 自动隐藏：启动台会铺满光标所在屏幕，鼠标必然离开 dock。
    // 真正的占用判断在 scheduleHide() 里查 m_launchPad.isActive()，这里只取消待执行的隐藏
    cancelHide();
    m_launchPad.open();
}

void DockWindow::openAppCenterForLaunchPad()
{
    // 与 dock 的「应用中心」是同一个对话框：只是选中的条目交给启动台而不是 dock。
    // 对话框保持打开，用户可以连续添加多个；每次选择立即落盘并刷新启动台
    AppCenterDialog dialog(m_skinManager.skin(), this);
    connect(&dialog, &AppCenterDialog::itemChosen, this,
            [this](const core::DockItem& item)
            {
                // 分隔符 / 内建功能没有可启动目标，加进启动台也点不开：给一条提示而不是静默丢弃
                if (!m_launchPad.addFromDockItem(item))
                {
                    showTransientHint(tr("「%1」没有可启动目标，不能加入启动台").arg(item.name));
                }
            });
    // 小部件是桌面窗口，不是可启动条目：从启动台入口进来时直接说明，不静默忽略
    connect(&dialog, &AppCenterDialog::widgetChosen, this,
            [this](const QString&)
            {
                showTransientHint(tr("小部件不能加入启动台，请从 dock 的添加菜单添加"));
            });
    dialog.exec();
}

void DockWindow::emptyRecycleBin()
{
    // 系统确认框是模态的，期间不能自动隐藏，否则确认框的父窗口会滑出屏幕
    ModalScope modal(m_visibility,
                     [this]()
                     {
                         if (!underMouse())
                         {
                             scheduleHide();
                         }
                     });
    cancelHide();

    QString error;
    if (!win::emptyRecycleBin(winId(), true, &error))
    {
        // 用户点「否」也走这里，只记日志不弹错误
        qCInfo(lcDock) << "empty recycle bin not completed:" << error;
    }
    m_recycleBin.refresh();
}

void DockWindow::addChildItem(qsizetype folderIndex)
{
    if (folderIndex < 0 || folderIndex >= itemCount())
    {
        return;
    }

    FolderEditDialog dlg(m_iconLoader, m_skinManager.skin(), this, nullptr);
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

    QList<core::DockItem> items = m_model.items();
    items[folderIndex].children.append(child);
    m_model.setItems(items);
    saveItems();
    update();
    // 列表菜单可能正开着这个 Folder：把新子项推给它，否则旧列表还能点到缺项的条目
    refreshFolderMenu(folderIndex);
    qCInfo(lcDock) << "child item added to folder" << items.at(folderIndex).id << ":" << child.name;
}

void DockWindow::removeChildItem(qsizetype folderIndex)
{
    if (folderIndex < 0 || folderIndex >= itemCount())
    {
        return;
    }

    const core::DockItem& folder = m_model.items().at(folderIndex);
    if (folder.children.isEmpty())
    {
        return;
    }

    QMenu submenu(this);
    for (qsizetype i = 0; i < folder.children.size(); ++i)
    {
        const core::DockChildItem& child = folder.children.at(i);
        const QString label =
            child.itemClass == core::ItemClass::Separator ? tr("— 分隔线 —") : child.name;
        QAction* action = submenu.addAction(label);
        connect(action, &QAction::triggered, this,
                [this, folderIndex, i]()
                {
                    QList<core::DockItem> items = m_model.items();
                    if (folderIndex < items.size() && i < items[folderIndex].children.size())
                    {
                        const QString childName = items[folderIndex].children.at(i).name;
                        items[folderIndex].children.removeAt(i);
                        m_model.setItems(items);
                        saveItems();
                        update();
                        // 列表菜单可能正开着这个 Folder：推新子项（删空时菜单会自己收起）
                        refreshFolderMenu(folderIndex);
                        qCInfo(lcDock) << "child item removed:" << childName;
                    }
                });
    }
    submenu.exec(QCursor::pos());
}

void DockWindow::launchItem(const core::DockItem& item, qsizetype index)
{
    // 「能不能点」查能力表，「点了做什么」只在下面这个 switch 分派：
    // 新增 ItemClass 变体时，编译器不会强制补 case，但 launchable 会先拦下未实现的动作，
    // 不会出现点下去没反应又没有日志的半接状态
    if (!core::traitsOf(item.itemClass).launchable)
    {
        return;
    }

    switch (item.itemClass)
    {
        case core::ItemClass::Launchpad:
            qCInfo(lcDock) << "open launch pad";
            openLaunchPad();
            return;
        case core::ItemClass::Widget:
        {
            widgets::WidgetType type = widgets::WidgetType::Clock;
            if (!widgets::parseWidgetType(item.target, &type))
            {
                qCWarning(lcDock) << "unknown widget type:" << item.target;
                return;
            }
            // 已有同类型实例：切换显隐；没有则新建一个（宿主负责落盘）
            showOrCreateWidget(type, true);
            return;
        }
        case core::ItemClass::StartMenu:
            qCInfo(lcDock) << "open start menu";
            if (!win::activateStartMenu())
            {
                qCWarning(lcDock) << "start menu activation rejected";
            }
            return;
        case core::ItemClass::Recycle:
            qCInfo(lcDock) << "open recycle bin";
            if (!QDesktopServices::openUrl(QUrl(QStringLiteral("shell:RecycleBinFolder"))))
            {
                qCWarning(lcDock) << "open recycle bin failed";
            }
            return;
        case core::ItemClass::Power:
            // 应用中心可以放「注销 / 关机 / 睡眠 / 重启 / 锁定」这类指定动作的电源条目；
            // target 为空才是默认电源菜单
            if (!item.target.isEmpty())
            {
                performPowerTarget(item.target, item.name);
                return;
            }
            showPowerMenu();
            return;
        case core::ItemClass::Folder:
            openFolderEntry(item, index);
            return;
        case core::ItemClass::Separator:
            // 分隔线不可启动（launchable 已拦截），保留显式分支让能力表与分派保持一致
            return;
        case core::ItemClass::App:
        case core::ItemClass::Url:
            openTarget(item);
            return;
        default:
            // 新增变体漏补分支时留下可诊断的日志，而不是点了没反应；
            // 打数值而不是字符串，避免 Count 哨兵 / 非法值被映射成 "app" 而误导
            qCWarning(lcDock) << "no launch action for item class"
                              << static_cast<qint32>(item.itemClass);
            return;
    }
}

void DockWindow::openFolderEntry(const core::DockItem& item, qsizetype index)
{
    // 再点一次同一个列表菜单图标 = 退出「选择状态」并收起列表（开关语义）
    if (m_folderMenu != nullptr && m_folderMenuId == item.id)
    {
        closeFolderMenu();
        return;
    }

    // children 为空时退回直接打开 target（旧配置 / 子项全部无效），不创建菜单
    if (item.children.isEmpty())
    {
        if (!item.target.isEmpty())
        {
            qCInfo(lcDock) << "folder fallback launch" << item.name;
            openTarget(item);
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
    freezeMagnify();

    // 锚点取**静止版面**里那一格的矩形（放大已归零，frameItemRect 给的就是静止矩形）
    const QRect iconRect =
        dock::frameItemRect(m_layout, m_frameLayout, m_frameLeadingShift, index, itemCount());
    const QRect screenAnchor(mapToGlobal(iconRect.topLeft()), iconRect.size());
    // 整个 dock 的屏幕矩形要交给菜单当保活区：选择状态下指针会停到别的图标上
    const QRect dockRect(mapToGlobal(QPoint(0, 0)), size());

    if (m_folderMenu != nullptr)
    {
        m_folderMenu->dismiss();
        delete m_folderMenu;
        m_folderMenu = nullptr;
    }
    m_folderMenu = new FolderMenu(m_iconLoader, nullptr);
    // 记下这个菜单对应哪个 Folder（存 id 而不是下标）：菜单打开期间 dock 顶层条目可能
    // 被拖入 / 删除 / 重排，下标会指错条目，落子项时按 id 现查才安全
    m_folderMenuId = item.id;
    // 子菜单跟随当前皮肤（面板配色由主 dock 传入，未传时用内置 Default）
    m_folderMenu->setSkin(m_skinManager.skin());
    // 子菜单打开期间抑制自动隐藏（与 contextMenuEvent 路径一致）：
    // 这一步改由 openAt() 的 stateChanged(true) 在槽里做，见 onFolderMenuStateChanged()
    // 拖入菜单的路径只负责交回来：写 DockModel 的地方仍然只有本类
    connect(m_folderMenu, &FolderMenu::childPathsDropped, this,
            &DockWindow::onFolderMenuPathsDropped);
    connect(m_folderMenu, &FolderMenu::closeRequested, this, &DockWindow::closeFolderMenu);
    // 「选择状态」由菜单自己的开合信号驱动：进入 / 退出各只有一处，
    // 收起路径再多（Esc / 点外面 / 离开保活区 / 收起列表 / 隐藏 dock）也不会漏恢复
    connect(m_folderMenu, &FolderMenu::stateChanged, this, &DockWindow::onFolderMenuStateChanged);
    // 右键菜单的动作同样只发信号：增删改与落盘都在本类里做
    connect(m_folderMenu, &FolderMenu::childEditRequested, this,
            &DockWindow::onFolderMenuChildEdit);
    connect(m_folderMenu, &FolderMenu::childRemoveRequested, this,
            &DockWindow::onFolderMenuChildRemove);
    connect(m_folderMenu, &FolderMenu::childMoveRequested, this,
            &DockWindow::onFolderMenuChildMove);
    connect(m_folderMenu, &FolderMenu::childRevealRequested, this,
            &DockWindow::onFolderMenuChildReveal);
    connect(m_folderMenu, &FolderMenu::childAddRequested, this, &DockWindow::onFolderMenuChildAdd);
    // 一次显示多少个图标来自 Dock 设置（默认 5，1–20），超出部分在菜单里滚动
    m_folderMenu->setMaxVisibleItems(m_model.settings().folderMenuVisibleItems);
    // 弹出方向由 dock 停靠边推导：底边向上、顶边向下、左边向右、右边向左。
    // openAt() 会发 stateChanged(true)：冻结放大与「菜单开着不自动隐藏」都在槽里做
    m_folderMenu->openAt(item.children, screenAnchor, dockEdge(), dockRect);
}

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

#if defined(MYDOCK_TESTING)
void DockWindow::openLaunchPadForDiagnostics()
{
    openLaunchPad();
}
#endif  // MYDOCK_TESTING

void DockWindow::openTarget(const core::DockItem& item)
{
    // 已在运行的应用程序先前置它的窗口（Windows 上点任务栏图标就是这个行为），
    // 否则第二实例转发后自行退出，用户看到的是「点了没反应」
    QString openError;
    const win::OpenPathResult result = win::openPathPreferRunning(item.target, &openError);
    if (result == win::OpenPathResult::Activated)
    {
        qCInfo(lcDock) << "activate" << item.name << item.target;
        return;
    }
    if (result == win::OpenPathResult::Launched)
    {
        qCInfo(lcDock) << "launch" << item.name << item.target;
        if (!openError.isEmpty())
        {
            qCInfo(lcDock).noquote() << "activation skipped:" << openError;
        }
        return;
    }
    if (result == win::OpenPathResult::Failed)
    {
        // 本地目标：shell 启动与默认关联都失败了（含「找不到文件」），提示一句，
        // 否则用户看到的就是「点了没反应」
        qCWarning(lcDock).noquote() << "launch failed:" << item.name << openError;
        showTransientHint(openError);
        return;
    }

    // 非本地路径（shell: / ms-settings: / URL）：交给系统按协议的默认处理
    const QUrl url(item.target);

    qCInfo(lcDock) << "launch" << item.name << url.toString();
    if (!QDesktopServices::openUrl(url))
    {
        qCWarning(lcDock) << "launch failed:" << url.toString();
    }
}

void DockWindow::toggleDesktopIcons()
{
    QString error;
    const std::optional<bool> visible = m_desktopIcons.isVisible(&error);
    if (!visible.has_value())
    {
        // nullopt = 查询失败（资源管理器未运行 / COM 不可用），与「当前是隐藏的」是两件事：
        // 拿不到状态时任何翻转都是猜（可能把用户想要的「显示」变成再隐藏一次），只提示不动作
        qCWarning(lcDock).noquote() << "query desktop icons failed:" << error;
        showTransientHint(tr("读取桌面图标状态失败：%1").arg(error));
        return;
    }
    const win::DesktopIconsSetResult result = m_desktopIcons.setVisible(!visible.value(), &error);
    if (result == win::DesktopIconsSetResult::Failed)
    {
        qCWarning(lcDock).noquote() << "toggle desktop icons failed:" << error;
        showTransientHint(tr("切换桌面图标失败：%1").arg(error));
        return;
    }
    // visible.value() 是切换前的状态：它可见时本次操作是隐藏，反之是显示
    const bool hidden = visible.value();
    qCInfo(lcDock) << "desktop icons visible:" << !hidden;
    // 记住用户这次的选择：退出 / 注销仍会恢复图标，但下次启动要按它重新隐藏
    updateDesktopIconsPreference(hidden);
    if (result == win::DesktopIconsSetResult::AppliedMarkerFailed)
    {
        // 桌面已切换但标记没同步：隐藏时没写上标记意味着退出后不会自动恢复，必须让用户知道
        qCWarning(lcDock).noquote() << "desktop icons marker not updated:" << error;
        showTransientHint(tr("桌面图标已切换，但未能记录状态：%1").arg(error));
    }
}

void DockWindow::updateDesktopIconsPreference(bool hidden)
{
    if (m_model.loadFailed() || m_model.settings().desktopIconsHidden == hidden)
    {
        return;
    }
    core::DockSettings settings = m_model.settings();
    settings.desktopIconsHidden = hidden;
    m_model.setSettings(settings);
    // 立即落盘而不是走防抖：退出 / 注销路径上事件循环可能很快就结束，300ms 的定时器
    // 来不及触发；Alt+I 是低频操作，多写一次配置的代价可以接受
    QString error;
    if (!m_model.save(&error))
    {
        qCWarning(lcDock).noquote() << "save desktop icons preference failed:" << error;
    }
}

bool DockWindow::applyDesktopIconsPreference(QStringView trigger)
{
    if (m_model.loadFailed())
    {
        // 配置没加载成功时模型里是默认值（false），按它判断会误判用户意图；
        // DockModel::save() 也拒绝写盘，整段跳过
        qCWarning(lcDock).noquote()
            << "skip desktop icons preference at" << trigger << ": config not loaded";
        return false;
    }
    if (!m_model.settings().desktopIconsHidden)
    {
        return true;
    }

    QString error;
    const std::optional<bool> visible = m_desktopIcons.isVisible(&error);
    if (!visible.has_value())
    {
        qCWarning(lcDock).noquote() << "query desktop icons failed at" << trigger << ":" << error;
        return false;
    }
    if (!visible.value())
    {
        // 图标已经是隐藏的：可能资源管理器自己记住了状态，dock 不再切换，也不写标记
        return true;
    }

    const win::DesktopIconsSetResult result = m_desktopIcons.setVisible(false, &error);
    if (result == win::DesktopIconsSetResult::Failed)
    {
        qCWarning(lcDock).noquote() << "hide desktop icons failed at" << trigger << ":" << error;
        return false;
    }
    qCInfo(lcDock).noquote() << "desktop icons hidden at" << trigger;
    if (result == win::DesktopIconsSetResult::AppliedMarkerFailed)
    {
        // 桌面已隐藏但标记没写成：本次退出不会自动恢复，必须留下可排查的日志
        qCWarning(lcDock).noquote()
            << "desktop icons marker not updated at" << trigger << ":" << error;
    }
    return true;
}

bool DockWindow::restoreHiddenDesktopIcons(QStringView trigger)
{
    QString error;
    switch (m_desktopIcons.restoreIfHiddenByDock(&error))
    {
        case win::DesktopIconsRestore::NotNeeded:
            return true;
        case win::DesktopIconsRestore::Restored:
            qCInfo(lcDock).noquote() << "desktop icons restored at" << trigger;
            return true;
        case win::DesktopIconsRestore::AlreadyVisible:
        {
            // 图标本来就可见（dock 运行期间用户自己从右键菜单显示过）：只删了残留标记，
            // 不能报成「已恢复」，否则排查时看不出这次到底动没动桌面。
            // 只有退出 / 注销路径把「已可见」当作手动显示并取消隐藏偏好；startup 的标记
            // 按定义是上次异常退出的残留，aboutToQuit 可能是 close 恢复失败后的重试，
            // 两者都不足以证明是用户手动显示，贸然清偏好会让「下次启动再隐藏」失效。
            const bool exitPath =
                trigger == u"close" || trigger == u"queryEndSession" || trigger == u"endSession";
            if (exitPath)
            {
                if (m_model.settings().desktopIconsHidden)
                {
                    qCInfo(lcDock).noquote() << "desktop icons preference cleared at" << trigger;
                }
                updateDesktopIconsPreference(false);
            }
            qCInfo(lcDock).noquote()
                << "desktop icons already visible, stale marker cleared at" << trigger;
            return true;
        }
        case win::DesktopIconsRestore::Failed:
            break;
    }
    // 失败时标记仍在：下一个恢复时机（退出、下次启动）会再试
    qCWarning(lcDock).noquote() << "restore desktop icons failed at" << trigger << ":" << error;
    return false;
}

void DockWindow::openSystemSettings()
{
    if (!QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:"))))
    {
        qCWarning(lcDock) << "open system settings failed";
        showTransientHint(tr("打开 Windows 设置失败"));
    }
}

void DockWindow::performPowerTarget(const QString& target, const QString& label)
{
    win::PowerAction action{};
    if (!win::powerActionFromKey(target, &action))
    {
        // 写入侧（应用中心）与这里共用
        // win::powerActionKey，正常情况下不会走到；留痕便于排查手改配置
        qCWarning(lcDock) << "unknown power target:" << target;
        return;
    }

    // 确认框 / 失败提示都是模态的，期间不能自动隐藏，否则对话框的父窗口会滑出屏幕
    ModalScope modal(m_visibility, {});

    cancelHide();

    bool proceed = true;
    if (action == win::PowerAction::Restart || action == win::PowerAction::Shutdown)
    {
        proceed = QMessageBox::question(this, tr("确认"), tr("确定要%1吗？").arg(label),
                                        QMessageBox::Yes | QMessageBox::No,
                                        QMessageBox::No) == QMessageBox::Yes;
    }

    if (proceed)
    {
        QString error;
        if (!win::performPowerAction(action, &error))
        {
            qCWarning(lcDock) << "power action failed:" << error;
            QMessageBox::warning(this, tr("操作失败"), tr("%1失败：%2").arg(label, error));
        }
    }
}

bool DockWindow::syncAutoStart(QString* error)
{
    // 配置没加载成功时模型里是默认设置（autoStart=false），照着对账会删掉用户真实打开
    // 的自启动项；DockModel::save() 在这种状态下也拒绝写盘，所以整个跳过，只报原因
    if (m_model.loadFailed())
    {
        if (error != nullptr)
        {
            *error = tr("配置文件未加载，已跳过自启动项对账");
        }
        return false;
    }
    // 只做一次「配置 → 注册表」的对账：开着的配置要保证值指向当前 exe（换过目录后旧
    // 路径失效），关着的配置要清掉遗留值。失败由调用方决定怎么提示（启动时只有日志）
    return win::applyAutoStart(m_model.settings().autoStart, error);
}

bool DockWindow::adoptInstallerOptions(QString* error)
{
    // 安装向导的选择以一次性注册表值交接：先写进 dock.json 再对账，Run 值才不会被误删。
    // 配置读失败时 adoptInstallerAutoStart() 不采纳也不删值，留给下次成功加载后再处理
    QString adoptError;
    switch (win::adoptInstallerAutoStart(m_model, win::InstallerOptionsTarget{}, &adoptError))
    {
        case win::InstallerAdoptResult::NotPresent:
        case win::InstallerAdoptResult::Adopted:
        case win::InstallerAdoptResult::DiscardedInvalid:
            return true;
        case win::InstallerAdoptResult::SkippedLoadFailed:
            if (error != nullptr)
            {
                *error = tr("配置文件未加载，已跳过安装器自启动选项");
            }
            return false;
        case win::InstallerAdoptResult::Failed:
            if (error != nullptr)
            {
                *error = adoptError;
            }
            return false;
    }
    return false;
}
}  // namespace my_dock::ui
