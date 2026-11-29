/**
 * @file   DockWindowMenu.cpp
 * @brief  Dock 的右键菜单构建与设置 / 图标对话框入口。
 *
 * @details
 * `DockWindow` 按职责拆成多个编译单元，本文件只放「用户看到的菜单与它触发的对话框」：
 * 空白处与图标上的两套菜单、电源菜单、图标设置 / Dock 设置入口（皮肤与透明度在 Dock 设置里）。
 * 菜单内容由 `DockAction` 的动作表决定，改菜单时同步改表与用例。
 */

#include <QAction>
#include <QContextMenuEvent>
#include <QCursor>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QStandardPaths>
#include <array>
#include <utility>

#include "core/AppInfo.hpp"
#include "core/ItemClassTraits.hpp"
#include "dock/MagnifyFrame.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/common/MenuActionIcons.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/dialogs/AppCenterDialog.hpp"
#include "ui/dialogs/DockSettingsDialog.hpp"
#include "ui/dialogs/FolderEditDialog.hpp"
#include "ui/dialogs/IconSettingsDialog.hpp"
#include "ui/dock/DockMenuBuilder.hpp"
#include "ui/dock/DockWindow.hpp"
#include "ui/dock/ModalScope.hpp"
#include "win/shell/Shortcut.hpp"
#include "win/system/AutoStart.hpp"
#include "win/system/PowerActions.hpp"

namespace my_dock::ui
{

namespace
{
/**
 * @brief 把快捷键拼进菜单文案。
 * @param text 动作文案。
 * @param key 快捷键文本；空串表示不拼。
 * @return `text` 或 `text (Ctrl+X)`。
 * @note 只拼文案、不 setShortcut：序列已由 win::GlobalHotkey 全局注册。
 */
QString withHotkeySuffix(const QString& text, const QString& key)
{
    const QString trimmed = key.trimmed();
    return trimmed.isEmpty() ? text : QStringLiteral("%1 (%2)").arg(text, trimmed);
}
}  // namespace
void DockWindow::contextMenuEvent(QContextMenuEvent* event)
{
    // 菜单是独立弹窗，打开期间 mouse leave 会触发自动隐藏，导致菜单锚点错位
    endPress();
    ModalScope modal(m_visibility,
                     [this]()
                     {
                         // 文件夹子菜单可能在 exec() 期间打开（点击「打开」创建），此时指针在
                         // 菜单上、不在 dock 上：照常 scheduleHide 会让 dock 滑走而子菜单留在原地
                         if (!underMouse() && m_folderMenu == nullptr)
                         {
                             scheduleHide();
                         }
                     });
    cancelHide();

    QMenu menu(this);
    // 圆角与半透明面板要求弹出窗口无边框 + 分层窗口，外壳统一由 MenuTheme 设置：
    // 不加这两个标志时 Windows 会用窗口底色填满圆角、alpha 也不参与合成
    applyMenuChrome(menu);
    // 菜单与 dock 同屏出现：样式表按当前皮肤生成；QMenu 没有 setIconSize()，
    // 图标边长由样式表里的 `QMenu::icon{width/height}` 控制（见 MenuTheme）
    menu.setStyleSheet(menuStyleSheet(m_skinManager.skin()));
    menu.setMinimumWidth(menuMinimumWidth());
    buildContextMenu(menu, dock::hitIndexAt(m_layout, m_frameLayout, m_frameLeadingShift,
                                            event->pos(), itemCount(), isDragGeometry()));
    // 子菜单是独立的 popup 顶层窗口，不会继承父菜单的窗口属性：
    // 不逐个设置的话「添加图标 / 小部件」等子菜单会退回不透明窗口
    for (QMenu* submenu : menu.findChildren<QMenu*>())
    {
        applyMenuChrome(*submenu);
        submenu->setStyleSheet(menuStyleSheet(m_skinManager.skin()));
        submenu->setMinimumWidth(menuMinimumWidth());
    }
    menu.exec(event->globalPos());
}

void DockWindow::buildContextMenu(QMenu& menu, qsizetype index)
{
    // 菜单结构由动作表决定（哪些动作、什么顺序、何时出现）；这里只提供
    // 「文案 / 图标 / 点了做什么」三件事，以及求值可见性所需的事实快照
    DockActionContext context;
    if (index >= 0 && index < itemCount())
    {
        const core::DockItem& item = m_model.items().at(index);
        context.item = &item;
    }
    context.recycleBinKnown = m_recycleBin.isKnown();
    context.recycleBinFull = m_recycleBin.isFull();

    const core::HotkeySettings& keys = m_model.settings().hotkeys;
    DockActionRenderer renderer;
    renderer.text = [&keys](DockActionId id)
    {
        switch (id)
        {
            case DockActionId::Open:
                return tr("打开");
            case DockActionId::AddIcon:
                return tr("添加图标");
            case DockActionId::AddCustomFile:
                return tr("自定义添加");
            case DockActionId::AddFolder:
                return tr("添加文件夹");
            case DockActionId::AppCenter:
                return tr("应用中心");
            case DockActionId::DeleteIcon:
                return tr("删除图标");
            case DockActionId::IconSettings:
                return tr("图标设置");
            case DockActionId::EmptyRecycleBin:
                return tr("清空回收站");
            case DockActionId::AddChildItem:
                return tr("添加子条目…");
            case DockActionId::RemoveChildItem:
                return tr("删除子条目…");
            case DockActionId::DockSettings:
                // 快捷键只拼进文案，**不** setShortcut：同一序列已由 win::GlobalHotkey
                // 全局注册，再挂 QShortcut 会让一次按键走两条路径、状态互相抵消
                return withHotkeySuffix(tr("Dock设置"), keys.openSettings);
            case DockActionId::HideDock:
                return withHotkeySuffix(tr("隐藏Dock"), keys.toggleDock);
            case DockActionId::LaunchPad:
                return tr("打开启动台");
            case DockActionId::Quit:
                return tr("退出Dock");
            case DockActionId::Count:
                break;
        }
        return QString();
    };
    renderer.icon = [this](DockActionId id)
    {
        const MenuAction action = menuActionOf(id);
        // Count 表示这一项没有专属图标（与原菜单一致：清空回收站 / 子条目操作都是纯文字）
        return action == MenuAction::Count ? QIcon() : actionIcon(action);
    };
    renderer.trigger = [this, index](DockActionId id)
    {
        switch (id)
        {
            case DockActionId::Open:
                openItem(index);
                break;
            case DockActionId::AddCustomFile:
                addCustomIcon();
                break;
            case DockActionId::AddFolder:
                addFolderShortcut();
                break;
            case DockActionId::AppCenter:
                openAppCenter();
                break;
            case DockActionId::DeleteIcon:
                deleteItem(index);
                break;
            case DockActionId::IconSettings:
                openIconSettings(index);
                break;
            case DockActionId::EmptyRecycleBin:
                emptyRecycleBin();
                break;
            case DockActionId::AddChildItem:
                addChildItem(index);
                break;
            case DockActionId::RemoveChildItem:
                removeChildItem(index);
                break;
            case DockActionId::DockSettings:
                openDockSettings();
                break;
            case DockActionId::HideDock:
                enterDoNotDisturb();
                break;
            case DockActionId::LaunchPad:
                openLaunchPad();
                break;
            case DockActionId::Quit:
                close();
                break;
            case DockActionId::AddIcon:
            case DockActionId::Count:
                break;
        }
    };
    buildDockMenu(menu, context, renderer);
}
void DockWindow::openAppCenter()
{
    // 对话框保持打开：用户可以连续添加多个图标；每次选择立即写入配置并应用
    AppCenterDialog dialog(m_skinManager.skin(), this);
    connect(&dialog, &AppCenterDialog::itemChosen, this,
            [this](const core::DockItem& item)
            {
                QList<core::DockItem> items = m_model.items();
                items.append(item);
                applyItems(std::move(items), true);
                qCInfo(lcDock) << "app center added:" << item.name << item.target;
            });
    // 小部件应用的落点是桌面：直接让宿主建窗口，不往 dock 里塞条目
    connect(&dialog, &AppCenterDialog::widgetChosen, this,
            [this, &dialog](const QString& widgetType)
            {
                widgets::WidgetType type = widgets::WidgetType::Clock;
                if (!widgets::parseWidgetType(widgetType, &type))
                {
                    qCWarning(lcDock) << "app center: unknown widget type" << widgetType;
                    return;
                }
                // 内置小部件默认单实例：已存在就复用并显示，不再新建
                if (showOrCreateWidget(type, false))
                {
                    showTransientHint(
                        tr("「%1」已在桌面，已为你显示").arg(widgets::widgetTypeDisplayName(type)));
                }
                else
                {
                    // 先给可见提示，失败时 commandFailed 会再报一次
                    showTransientHint(tr("正在添加「%1」小部件…").arg(widgetType));
                    qCInfo(lcDock) << "app center: requested widget" << widgetType;
                }
                // 应用中心是置顶模态框：新窗口的「短暂浮前」会被它盖住。关掉对话框，
                // 用户才能立刻看到新增的小部件，而不是以为点了没反应
                dialog.accept();
            });
    dialog.exec();
}

MenuAction DockWindow::menuActionOf(DockActionId id) const
{
    switch (id)
    {
        case DockActionId::Open:
            return MenuAction::Open;
        case DockActionId::AddIcon:
            return MenuAction::AddIcon;
        case DockActionId::AddCustomFile:
            return MenuAction::AddCustomFile;
        case DockActionId::AddFolder:
            return MenuAction::AddFolder;
        case DockActionId::AppCenter:
            return MenuAction::AppCenter;
        case DockActionId::DeleteIcon:
            return MenuAction::DeleteIcon;
        case DockActionId::IconSettings:
            return MenuAction::IconSettings;
        case DockActionId::DockSettings:
            return MenuAction::DockSettings;
        case DockActionId::HideDock:
            return MenuAction::HideDock;
        case DockActionId::LaunchPad:
            return MenuAction::LaunchPad;
        case DockActionId::Quit:
            return MenuAction::QuitDock;
        case DockActionId::EmptyRecycleBin:
        case DockActionId::AddChildItem:
        case DockActionId::RemoveChildItem:
        case DockActionId::Count:
            // 这三项在原菜单里就没有图标，保持原样
            return MenuAction::Count;
    }
    return MenuAction::Count;
}
QIcon DockWindow::actionIcon(MenuAction action) const
{
    return menuIcon(action, menuTextColor(m_skinManager.skin()), devicePixelRatioF());
}

void DockWindow::openIconSettings(qsizetype index)
{
    if (index < 0 || index >= itemCount())
    {
        return;
    }

    const core::DockItem original = m_model.items().at(index);
    // 模态对话框期间禁止自动隐藏：dock 滑出屏幕会把对话框一起带走。
    // 收尾必须写在回调里：作用域存活期间 shouldScheduleHide() 恒为 false
    ModalScope modal(m_visibility,
                     [this]()
                     {
                         if (!underMouse())
                         {
                             scheduleHide();
                         }
                     });
    cancelHide();

    IconSettingsDialog dialog(original, m_iconLoader, m_skinManager.skin(), this);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    if (accepted)
    {
        const QString target = dialog.editedTarget();
        const QString iconPath = dialog.editedIconPath();
        const core::ItemClass itemClass = dialog.editedItemClass();
        if (target != original.target || iconPath != original.iconPath ||
            itemClass != original.itemClass)
        {
            QList<core::DockItem> items = m_model.items();
            // 同上：对话框是模态的，回来时下标与身份都要重新校验，否则会改到别的条目
            if (index >= items.size() || items.at(index).id != original.id)
            {
                qCWarning(lcDock) << "icon settings target vanished:" << index;
            }
            else
            {
                items[index].target = target;
                items[index].iconPath = iconPath;
                items[index].itemClass = itemClass;
                items[index].name = dialog.editedName();
                // 图标缓存键含 target|iconPath：改过任一项后旧键不再命中，重新预热即可
                applyItems(std::move(items), true);
                qCInfo(lcDock) << "item settings saved:" << original.name;
            }
        }
    }

}


void DockWindow::openDockSettings()
{
    // Alt+T 是全局热键，模态对话框的嵌套事件循环里仍会触发：没有这道闸门会叠出第二个
    // 设置窗口，两份快照互相覆盖
    if (m_settingsDialogOpen)
    {
        return;
    }
    m_settingsDialogOpen = true;
    // 模态窗口期间禁止自动隐藏：dock 滑出屏幕会把设置窗口一起带走
    ModalScope modal(m_visibility,
                     [this]()
                     {
                         if (!underMouse())
                         {
                             scheduleHide();
                         }
                     });
    cancelHide();
    // 打开设置即把运行期的自动降档复位到用户选择的档位：否则下拉框显示 120、
    // 实际在 90，用户重新选 120 时值没变、不会触发任何动作
    applyFrameRate(m_model.settings().renderFps);

    // 打开前的热键快照：编辑期间不重新注册（见下面的注释），关闭后靠它判断要不要注册
    const core::HotkeySettings hotkeysBefore = m_model.settings().hotkeys;

    DockSettingsDialog dialog(m_model.settings(), m_skinManager.availableSkins(),
                              m_skinManager.skin(), this);

    // 打开设置前先对一次账：程序换过目录时把注册表里的旧路径改写成当前 exe，让「开机
    // 自启动」开关显示的状态与真实注册表一致。失败要告知用户而不是只写日志，否则用户
    // 看到的是「开关开着、注册表里却没有」的假状态
    QString autoStartSyncError;
    if (!syncAutoStart(&autoStartSyncError))
    {
        qCWarning(lcDock).noquote() << "sync autostart failed:" << autoStartSyncError;
        const QString message = tr("同步自启动项失败：%1").arg(autoStartSyncError);
        dialog.setAutoStartState(m_model.settings().autoStart, message);
        // 设置窗口还没显示、默认停在「位置」页，行为页里的红字提示用户看不到，
        // 所以再弹一次，保证失败不会被静默
        QMessageBox::warning(&dialog, tr("开机自启动"), message);
    }

    connect(&dialog, &DockSettingsDialog::settingsEdited, this,
            // dialog 的生命周期覆盖这些连接，按引用捕获即可
            [this, &dialog](const core::DockSettings& next)
            {
                // 快捷键也归对话框自己管（「快捷键」页就是编辑器），整份写回即可，
                // 不再像以前那样从模型里把 hotkeys 覆盖回去
                const core::DockSettings before = m_model.settings();
                m_model.setSettings(next);
                // 取副本而不是引用：下面写自启动失败时要 setSettings() 回滚，引用会失效
                const core::DockSettings after = m_model.settings();

                // 按「改了什么」决定要做多少事：皮肤/透明度/圆角才重读皮肤并通知宿主，
                // 只有布局相关字段才重建几何；纯行为开关只同步定时器与重绘
                const bool skinChanged = after.skin != before.skin ||
                                         after.opacity != before.opacity ||
                                         after.cornerRadius != before.cornerRadius;
                const bool layoutChanged =
                    after.iconSize != before.iconSize || after.iconSpacing != before.iconSpacing ||
                    after.mainAxisPadding != before.mainAxisPadding ||
                    after.magnifyPercent != before.magnifyPercent || after.edge != before.edge;
                const bool workAreaChanged =
                    after.autoHide != before.autoHide ||
                    after.reserveWorkArea != before.reserveWorkArea ||
                    after.hideDelayMs != before.hideDelayMs ||
                    after.showRunDot != before.showRunDot ||
                    after.showHoverPreview != before.showHoverPreview ||
                    after.hideItemNames != before.hideItemNames ||
                    after.folderMenuVisibleItems != before.folderMenuVisibleItems;
                // 帧率不属于几何，但必须立刻改定时器步进并下发给启动台，不能等下次重开
                const bool fpsChanged = after.renderFps != before.renderFps;
                // 快捷键改动在编辑期间只落盘、不注册：registerGlobalHotkeys() 会调
                // RegisterHotKey，那是全局抢占。exec() 之前已经 unregisterAll() 把旧热键
                // 全部释放，关闭后由调用方无条件重注册（见 exec() 之后的注释）
                const bool hotkeysChanged = after.hotkeys != before.hotkeys;

                // 自启动开关：唯一会写注册表的一步。失败要把模型里的值回滚成改动前的，
                // 否则配置会停在「开关显示开启、注册表里没有」的假状态。回滚后若本次没有
                // 其它字段变化，下面的提前 return 会直接结束——文件里本来就是旧值，不需要
                // 补写；回填显示与原因提示由对话框负责（它自己也持有一份设置副本）
                bool autoStartApplied = false;
                if (after.autoStart != before.autoStart)
                {
                    QString applyError;
                    // 配置没加载成功时 DockModel::save() 拒绝写盘：这时写注册表会和配置
                    // 分叉（下次成功加载后又被对账改回去），当成失败处理更诚实
                    bool applied = false;
                    if (m_model.loadFailed())
                    {
                        applyError = tr("配置文件未加载，设置无法保存");
                    }
                    else
                    {
                        applied = win::applyAutoStart(after.autoStart, &applyError);
                    }
                    if (applied)
                    {
                        autoStartApplied = true;
                        dialog.setAutoStartState(after.autoStart, QString());
                    }
                    else
                    {
                        core::DockSettings reverted = m_model.settings();
                        reverted.autoStart = before.autoStart;
                        m_model.setSettings(reverted);
                        const QString message = tr("设置开机自启动失败：%1").arg(applyError);
                        qCWarning(lcDock).noquote() << "apply autostart failed:" << applyError;
                        dialog.setAutoStartState(before.autoStart, message);
                        QMessageBox::warning(&dialog, tr("开机自启动"), message);
                    }
                }

                if (!skinChanged && !layoutChanged && !workAreaChanged && !fpsChanged &&
                    !hotkeysChanged && !autoStartApplied)
                {
                    return;
                }

                if (skinChanged)
                {
                    m_skinManager.apply(after.skin, after.cornerRadius, after.opacity);
                    // 设置窗口自己也要换配色，否则会停在旧皮肤的颜色上
                    dialog.applySkin(m_skinManager.skin());
                }
                if (layoutChanged)
                {
                    applySettings();
                }
                else
                {
                    if (fpsChanged)
                    {
                        // 只改帧率时不必重建布局，但定时器与启动台必须立刻换成新步进
                        applyFrameRate(after.renderFps);
                    }
                    m_visibility.setHideDelayMs(after.hideDelayMs);
                    if (after.folderMenuVisibleItems != before.folderMenuVisibleItems &&
                        m_folderMenu != nullptr)
                    {
                        m_folderMenu->setMaxVisibleItems(after.folderMenuVisibleItems);
                    }
                    if (workAreaChanged)
                    {
                        refreshWorkAreaReservation();
                    }
                    updateHover(-1);
                    update();
                    // 纯行为改动不会走 applySettings()，这里补上「关掉自动隐藏后唤出」
                    revealIfAutoHideTurnedOff(before.autoHide);
                }
                scheduleSettingsSave();
            });
    // 编辑期间先释放全部全局热键：这些组合注册着的时候，RegisterHotKey 属于全局抢占，
    // 用户想把 Alt+D 之类录进设置窗口的 QKeySequenceEdit 时按键会被系统直接送进 dock
    // （编辑框收不到，甚至会真的触发一次 dock 动作）。释放后编辑框才能正常录入
    m_hotkeys->unregisterAll();

    dialog.exec();

    // 关闭后**无条件**重注册：上面释放过，用户即使没改键也必须恢复，
    // 否则整个 dock 的全局热键会一直失效——这是「只在有改动时才注册」最容易踩的陷阱。
    // 只有热键真的变了才额外 save()：注册用内存里的值，save() 只是保证配置已落盘，
    // 不依赖 scheduleSettingsSave() 的延迟（窗口关闭后进程可能很快退出）
    const core::HotkeySettings hotkeysAfter = m_model.settings().hotkeys;
    registerGlobalHotkeys();
    if (hotkeysAfter != hotkeysBefore)
    {
        QString error;
        if (!m_model.save(&error))
        {
            qCWarning(lcDock).noquote() << "save hotkey settings failed:" << error;
        }
        qCInfo(lcDock) << "hotkey settings updated from dock settings dialog";
    }

    m_settingsDialogOpen = false;
}

void DockWindow::showPowerMenu()
{
    endPress();
    ModalScope modal(m_visibility,
                     [this]()
                     {
                         if (!underMouse())
                         {
                             scheduleHide();
                         }
                     });
    cancelHide();

    QMenu menu(this);
    // 与 dock 右键菜单同一套样式、图标与圆角：外壳统一由 MenuTheme 设置
    applyMenuChrome(menu);
    menu.setStyleSheet(menuStyleSheet(m_skinManager.skin()));
    menu.setMinimumWidth(menuMinimumWidth());
    QAction* lockAction = menu.addAction(actionIcon(MenuAction::Lock), tr("锁定"));
    QAction* sleepAction = menu.addAction(actionIcon(MenuAction::Sleep), tr("睡眠"));
    menu.addSeparator();
    QAction* signOutAction = menu.addAction(actionIcon(MenuAction::SignOut), tr("注销"));
    QAction* restartAction = menu.addAction(actionIcon(MenuAction::Restart), tr("重启"));
    QAction* shutdownAction = menu.addAction(actionIcon(MenuAction::Shutdown), tr("关机"));

    // 菜单关闭后还可能弹出确认框 / 失败提示（都是模态的），期间同样不能自动隐藏，
    // 否则对话框的父窗口会滑出屏幕；因此 m_visibility.isContextMenuOpen() 在函数末尾才复位
    QAction* chosen = menu.exec(QCursor::pos());

    if (chosen != nullptr)
    {
        struct Entry
        {
            QAction* action;
            win::PowerAction power;
            QString label;
            bool confirm;
        };

        const std::array<Entry, 5> entries = {{
            {lockAction, win::PowerAction::Lock, tr("锁定"), false},
            {sleepAction, win::PowerAction::Sleep, tr("睡眠"), false},
            {signOutAction, win::PowerAction::SignOut, tr("注销"), false},
            {restartAction, win::PowerAction::Restart, tr("重启"), true},
            {shutdownAction, win::PowerAction::Shutdown, tr("关机"), true},
        }};

        for (const Entry& entry : entries)
        {
            if (entry.action != chosen)
            {
                continue;
            }

            if (entry.confirm)
            {
                const QMessageBox::StandardButton answer =
                    QMessageBox::question(this, tr("确认"), tr("确定要%1吗？").arg(entry.label),
                                          QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
                if (answer != QMessageBox::Yes)
                {
                    break;
                }
            }

            QString error;
            if (!win::performPowerAction(entry.power, &error))
            {
                // 失败只写日志的话用户会以为点了没反应；这里同时给出可见提示
                qCWarning(lcDock) << "power action failed:" << error;
                QMessageBox::warning(this, tr("操作失败"),
                                     tr("%1失败：%2").arg(entry.label, error));
            }
            break;
        }
    }
}

}  // namespace my_dock::ui
