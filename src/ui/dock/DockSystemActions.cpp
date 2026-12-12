/**
 * @file   DockSystemActions.cpp
 * @brief  DockSystemActions 的实现：条目命令、设置与电源动作、开机自启与桌面图标开关。
 *
 * @note 只在 GUI 线程调用：对话框、菜单、shell 与注册表操作都要求 GUI / STA 线程。
 */
#include <QAction>
#include <QCoreApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QObject>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>
#include <QWidget>
#include <array>
#include <optional>
#include <utility>

#include "core/DockModel.hpp"
#include "core/ItemClassTraits.hpp"
#include "core/PathText.hpp"
#include "render/SkinManager.hpp"
#include "ui/common/ExplorerReveal.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/dialogs/AppCenterDialog.hpp"
#include "ui/dialogs/DockSettingsDialog.hpp"
#include "ui/dialogs/FolderEditDialog.hpp"
#include "ui/dialogs/IconSettingsDialog.hpp"
#include "ui/dock/DockItemActions.hpp"
#include "ui/dock/DockSystemActions.hpp"
#include "ui/dock/DockVisibilityController.hpp"
#include "ui/dock/DockWindow.hpp"
#include "ui/dock/ModalScope.hpp"
#include "ui/launchpad/LaunchPadController.hpp"
#include "win/input/StartMenu.hpp"
#include "win/shell/AppLaunch.hpp"
#include "win/shell/IconLoader.hpp"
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

DockSystemActions::DockSystemActions(Context context) : m_context(context)
{
}

void DockSystemActions::setCallbacks(Callbacks callbacks)
{
    m_callbacks = std::move(callbacks);
}

// ---- 应用中心、图标设置与 Dock 设置 ----

void DockSystemActions::openAppCenter()
{
    // 对话框保持打开：用户可以连续添加多个图标；每次选择立即写入配置并应用
    AppCenterDialog dialog(m_context.skin.skin(), &m_context.window);
    QObject::connect(&dialog, &AppCenterDialog::itemChosen, &m_context.window,
                     [this](const core::DockItem& item)
                     {
                         QList<core::DockItem> items = m_context.model.items();
                         items.append(item);
                         applyItems(std::move(items), true);
                         qCInfo(lcDock) << "app center added:" << item.name << item.target;
                     });
    // 小部件应用的落点是桌面：直接让宿主建窗口，不往 dock 里塞条目
    QObject::connect(
        &dialog, &AppCenterDialog::widgetChosen, &m_context.window,
        [this, &dialog](const QString& widgetType)
        {
            widgets::WidgetType type = widgets::WidgetType::Clock;
            if (!widgets::parseWidgetType(widgetType, &type))
            {
                qCWarning(lcDock) << "app center: unknown widget type" << widgetType;
                return;
            }
            // 内置小部件默认单实例：已存在就复用并显示，不再新建
            if (m_callbacks.showOrCreateWidget(type, false))
            {
                m_callbacks.showTransientHint(
                    dockTr("「%1」已在桌面，已为你显示").arg(widgets::widgetTypeDisplayName(type)));
            }
            else
            {
                // 先给可见提示，失败时 commandFailed 会再报一次
                m_callbacks.showTransientHint(dockTr("正在添加「%1」小部件…").arg(widgetType));
                qCInfo(lcDock) << "app center: requested widget" << widgetType;
            }
            // 应用中心是置顶模态框：新窗口的「短暂浮前」会被它盖住。关掉对话框，
            // 用户才能立刻看到新增的小部件，而不是以为点了没反应
            dialog.accept();
        });
    dialog.exec();
}

void DockSystemActions::openIconSettings(qsizetype index)
{
    if (index < 0 || index >= m_context.model.items().size())
    {
        return;
    }

    const core::DockItem original = m_context.model.items().at(index);
    // 模态对话框期间禁止自动隐藏：dock 滑出屏幕会把对话框一起带走。
    // 收尾必须写在回调里：作用域存活期间 shouldScheduleHide() 恒为 false
    ModalScope modal(m_context.visibility, m_callbacks.scheduleHideUnlessUnderMouse);
    m_context.visibility.cancelHide();

    IconSettingsDialog dialog(original, m_context.icons, m_context.skin.skin(), &m_context.window);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    if (accepted)
    {
        const QString target = dialog.editedTarget();
        const QString iconPath = dialog.editedIconPath();
        const core::ItemClass itemClass = dialog.editedItemClass();
        if (target != original.target || iconPath != original.iconPath ||
            itemClass != original.itemClass)
        {
            QList<core::DockItem> items = m_context.model.items();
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

void DockSystemActions::openDockSettings()
{
    // Alt+T 是全局热键，模态对话框的嵌套事件循环里仍会触发：没有这道闸门会叠出第二个
    // 设置窗口，两份快照互相覆盖
    if (m_settingsDialogOpen)
    {
        return;
    }
    m_settingsDialogOpen = true;
    // 模态窗口期间禁止自动隐藏：dock 滑出屏幕会把设置窗口一起带走
    ModalScope modal(m_context.visibility, m_callbacks.scheduleHideUnlessUnderMouse);
    m_context.visibility.cancelHide();
    // 打开设置即把运行期的自动降档复位到用户选择的档位：否则下拉框显示 120、
    // 实际在 90，用户重新选 120 时值没变、不会触发任何动作
    m_callbacks.applyFrameRate(m_context.model.settings().renderFps);

    // 打开前的热键快照：编辑期间不重新注册（见下面的注释），关闭后靠它判断要不要注册
    const core::HotkeySettings hotkeysBefore = m_context.model.settings().hotkeys;

    DockSettingsDialog dialog(m_context.model.settings(), m_context.skin.availableSkins(),
                              m_context.skin.skin(), &m_context.window);

    // 打开设置前先对一次账：程序换过目录时把注册表里的旧路径改写成当前 exe，让「开机
    // 自启动」开关显示的状态与真实注册表一致。失败要告知用户而不是只写日志，否则用户
    // 看到的是「开关开着、注册表里却没有」的假状态
    QString autoStartSyncError;
    if (!syncAutoStart(&autoStartSyncError))
    {
        qCWarning(lcDock).noquote() << "sync autostart failed:" << autoStartSyncError;
        const QString message = dockTr("同步自启动项失败：%1").arg(autoStartSyncError);
        dialog.setAutoStartState(m_context.model.settings().autoStart, message);
        // 设置窗口还没显示、默认停在「位置」页，行为页里的红字提示用户看不到，
        // 所以再弹一次，保证失败不会被静默
        QMessageBox::warning(&dialog, dockTr("开机自启动"), message);
    }

    QObject::connect(&dialog, &DockSettingsDialog::settingsEdited, &m_context.window,
                     // dialog 的生命周期覆盖这些连接，按引用捕获即可
                     [this, &dialog](const core::DockSettings& next)
                     {
                         // 快捷键由对话框自己管理（「快捷键」页就是编辑器），因此整份写回模型
                         const core::DockSettings before = m_context.model.settings();
                         m_context.model.setSettings(next);
                         applyEditedSettings(before, dialog);
                     });
    // 编辑期间先释放全部全局热键：这些组合注册着的时候，RegisterHotKey 属于全局抢占，
    // 用户想把 Alt+D 之类录进设置窗口的 QKeySequenceEdit 时按键会被系统直接送进 dock
    // （编辑框收不到，甚至会真的触发一次 dock 动作）。释放后编辑框才能正常录入
    m_callbacks.releaseGlobalHotkeys();

    dialog.exec();

    // 关闭后**无条件**重注册：上面释放过，用户即使没改键也必须恢复，
    // 否则整个 dock 的全局热键会一直失效——这是「只在有改动时才注册」最容易踩的陷阱。
    // 只有热键真的变了才额外 save()：注册用内存里的值，save() 只是保证配置已落盘，
    // 不依赖延迟落盘（窗口关闭后进程可能很快退出）
    const core::HotkeySettings hotkeysAfter = m_context.model.settings().hotkeys;
    m_callbacks.registerGlobalHotkeys();
    if (hotkeysAfter != hotkeysBefore)
    {
        QString error;
        if (!m_context.model.save(&error))
        {
            qCWarning(lcDock).noquote() << "save hotkey settings failed:" << error;
        }
        qCInfo(lcDock) << "hotkey settings updated from dock settings dialog";
    }

    m_settingsDialogOpen = false;
}

void DockSystemActions::applyEditedSettings(const core::DockSettings& before,
                                            DockSettingsDialog& dialog)
{
    // 取副本而不是引用：下面写自启动失败时要 setSettings() 回滚，引用会失效
    const core::DockSettings after = m_context.model.settings();

    // 按「改了什么」决定要做多少事：皮肤/透明度/圆角才重读皮肤并通知宿主，
    // 只有布局相关字段才重建几何；纯行为开关只同步定时器与重绘
    const bool skinChanged = after.skin != before.skin || after.opacity != before.opacity ||
                             after.cornerRadius != before.cornerRadius;
    const bool layoutChanged =
        after.iconSize != before.iconSize || after.iconSpacing != before.iconSpacing ||
        after.mainAxisPadding != before.mainAxisPadding ||
        after.magnifyPercent != before.magnifyPercent || after.edge != before.edge;
    const bool workAreaChanged =
        after.autoHide != before.autoHide || after.reserveWorkArea != before.reserveWorkArea ||
        after.hideDelayMs != before.hideDelayMs || after.showRunDot != before.showRunDot ||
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
        if (m_context.model.loadFailed())
        {
            applyError = dockTr("配置文件未加载，设置无法保存");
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
            core::DockSettings reverted = m_context.model.settings();
            reverted.autoStart = before.autoStart;
            m_context.model.setSettings(reverted);
            const QString message = dockTr("设置开机自启动失败：%1").arg(applyError);
            qCWarning(lcDock).noquote() << "apply autostart failed:" << applyError;
            dialog.setAutoStartState(before.autoStart, message);
            QMessageBox::warning(&dialog, dockTr("开机自启动"), message);
        }
    }

    if (!skinChanged && !layoutChanged && !workAreaChanged && !fpsChanged && !hotkeysChanged &&
        !autoStartApplied)
    {
        return;
    }

    if (skinChanged)
    {
        m_context.skin.apply(after.skin, after.cornerRadius, after.opacity);
        // 设置窗口自己也要换配色，否则会停在旧皮肤的颜色上
        dialog.applySkin(m_context.skin.skin());
    }
    if (layoutChanged)
    {
        m_callbacks.applySettings();
    }
    else
    {
        if (fpsChanged)
        {
            // 只改帧率时不必重建布局，但定时器与启动台必须立刻换成新步进
            m_callbacks.applyFrameRate(after.renderFps);
        }
        m_context.visibility.setHideDelayMs(after.hideDelayMs);
        if (after.folderMenuVisibleItems != before.folderMenuVisibleItems &&
            m_context.folderMenu != nullptr)
        {
            m_context.folderMenu->setMaxVisibleItems(after.folderMenuVisibleItems);
        }
        if (workAreaChanged)
        {
            m_callbacks.refreshWorkAreaReservation();
        }
        m_callbacks.updateHover(-1);
        m_context.window.update();
        // 纯行为改动不会走 applySettings()，这里补上「关掉自动隐藏后唤出」
        m_callbacks.revealIfAutoHideTurnedOff(before.autoHide);
    }
    m_callbacks.scheduleSettingsSave();
}

// ---- 电源与系统设置 ----

void DockSystemActions::showPowerMenu()
{
    m_callbacks.endPress();
    ModalScope modal(m_context.visibility, m_callbacks.scheduleHideUnlessUnderMouse);
    m_context.visibility.cancelHide();

    QMenu menu(&m_context.window);
    // 与 dock 右键菜单同一套样式、图标与圆角：外壳统一由 MenuTheme 设置
    applyMenuChrome(menu);
    menu.setStyleSheet(menuStyleSheet(m_context.skin.skin()));
    menu.setMinimumWidth(menuMinimumWidth());
    QAction* lockAction = menu.addAction(m_callbacks.actionIcon(MenuAction::Lock), dockTr("锁定"));
    QAction* sleepAction =
        menu.addAction(m_callbacks.actionIcon(MenuAction::Sleep), dockTr("睡眠"));
    menu.addSeparator();
    QAction* signOutAction =
        menu.addAction(m_callbacks.actionIcon(MenuAction::SignOut), dockTr("注销"));
    QAction* restartAction =
        menu.addAction(m_callbacks.actionIcon(MenuAction::Restart), dockTr("重启"));
    QAction* shutdownAction =
        menu.addAction(m_callbacks.actionIcon(MenuAction::Shutdown), dockTr("关机"));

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
            {lockAction, win::PowerAction::Lock, dockTr("锁定"), false},
            {sleepAction, win::PowerAction::Sleep, dockTr("睡眠"), false},
            {signOutAction, win::PowerAction::SignOut, dockTr("注销"), false},
            {restartAction, win::PowerAction::Restart, dockTr("重启"), true},
            {shutdownAction, win::PowerAction::Shutdown, dockTr("关机"), true},
        }};

        for (const Entry& entry : entries)
        {
            if (entry.action != chosen)
            {
                continue;
            }

            if (entry.confirm)
            {
                const QMessageBox::StandardButton answer = QMessageBox::question(
                    &m_context.window, dockTr("确认"), dockTr("确定要%1吗？").arg(entry.label),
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
                QMessageBox::warning(&m_context.window, dockTr("操作失败"),
                                     dockTr("%1失败：%2").arg(entry.label, error));
            }
            break;
        }
    }
}

void DockSystemActions::performPowerTarget(const QString& target, const QString& label)
{
    win::PowerAction action{};
    if (!win::powerActionFromKey(target, &action))
    {
        // 写入侧（应用中心）与这里共用 win::powerActionKey，正常情况下不会走到；
        // 留痕便于排查手改配置
        qCWarning(lcDock) << "unknown power target:" << target;
        return;
    }

    // 确认框 / 失败提示都是模态的，期间不能自动隐藏，否则对话框的父窗口会滑出屏幕
    ModalScope modal(m_context.visibility, {});

    m_context.visibility.cancelHide();

    bool proceed = true;
    if (action == win::PowerAction::Restart || action == win::PowerAction::Shutdown)
    {
        proceed = QMessageBox::question(
                      &m_context.window, dockTr("确认"), dockTr("确定要%1吗？").arg(label),
                      QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    }

    if (proceed)
    {
        QString error;
        if (!win::performPowerAction(action, &error))
        {
            qCWarning(lcDock) << "power action failed:" << error;
            QMessageBox::warning(&m_context.window, dockTr("操作失败"),
                                 dockTr("%1失败：%2").arg(label, error));
        }
    }
}

void DockSystemActions::openSystemSettings()
{
    if (!QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:"))))
    {
        qCWarning(lcDock) << "open system settings failed";
        m_callbacks.showTransientHint(dockTr("打开 Windows 设置失败"));
    }
}

// ---- 开机自启 ----

bool DockSystemActions::syncAutoStart(QString* error)
{
    // 配置没加载成功时模型里是默认设置（autoStart=false），照着对账会删掉用户真实打开
    // 的自启动项；DockModel::save() 在这种状态下也拒绝写盘，所以整个跳过，只报原因
    if (m_context.model.loadFailed())
    {
        if (error != nullptr)
        {
            *error = dockTr("配置文件未加载，已跳过自启动项对账");
        }
        return false;
    }
    // 只做一次「配置 → 注册表」的对账：开着的配置要保证值指向当前 exe（换过目录后旧
    // 路径失效），关着的配置要清掉遗留值。失败由调用方决定怎么提示（启动时只有日志）
    return win::applyAutoStart(m_context.model.settings().autoStart, error);
}

bool DockSystemActions::adoptInstallerOptions(QString* error)
{
    // 安装向导的选择以一次性注册表值交接：先写进 dock.json 再对账，Run 值才不会被误删。
    // 配置读失败时 adoptInstallerAutoStart() 不采纳也不删值，留给下次成功加载后再处理
    QString adoptError;
    switch (
        win::adoptInstallerAutoStart(m_context.model, win::InstallerOptionsTarget{}, &adoptError))
    {
        case win::InstallerAdoptResult::NotPresent:
        case win::InstallerAdoptResult::Adopted:
        case win::InstallerAdoptResult::DiscardedInvalid:
            return true;
        case win::InstallerAdoptResult::SkippedLoadFailed:
            if (error != nullptr)
            {
                *error = dockTr("配置文件未加载，已跳过安装器自启动选项");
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

// ---- 条目层面的命令 ----

void DockSystemActions::openItem(qsizetype index)
{
    if (index < 0 || index >= m_context.model.items().size())
    {
        return;
    }
    // 与左键点击同一条分派：Folder 展开子 dock、回收站 / 电源 / 启动台各走原有动作
    launchItem(m_context.model.items().at(index), index);
}

void DockSystemActions::addCustomIcon()
{
    const QString startDir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString path = QFileDialog::getOpenFileName(
        &m_context.window, dockTr("选择要添加到 Dock 的程序"), startDir,
        dockTr("程序 (*.exe *.EXE *.lnk *.LNK);;所有文件 (*.*)"));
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

    QList<core::DockItem> items = m_context.model.items();
    items.append(item);
    applyItems(std::move(items), true);
    qCInfo(lcDock) << "icon added:" << item.name << item.target;
}

void DockSystemActions::addFolderShortcut()
{
    // 文件夹选择框用 Qt 非原生控件（Look in / Directory / Choose 布局）
    QFileDialog dialog(&m_context.window, dockTr("请选择一个文件夹"));
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setOption(QFileDialog::ShowDirsOnly, true);
    dialog.setFileMode(QFileDialog::Directory);
    dialog.setLabelText(QFileDialog::Accept, dockTr("选择"));
    dialog.setLabelText(QFileDialog::Reject, dockTr("取消"));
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

    QList<core::DockItem> items = m_context.model.items();
    items.append(item);
    applyItems(std::move(items), true);
    qCInfo(lcDock) << "folder shortcut added:" << item.name << item.target;
}

bool DockSystemActions::isItemDeletable(qsizetype index) const
{
    // 所有 dock 条目都允许删除（用户要求：默认条目也能删）。
    // 唯一例外是越界下标。删到最后一条时会恢复默认图标集，见 deleteItem()
    return index >= 0 && index < m_context.model.items().size();
}

void DockSystemActions::deleteItem(qsizetype index)
{
    if (!isItemDeletable(index))
    {
        return;
    }

    // 直接删，不再弹二次确认（用户要求：右键「删除图标」即生效）。
    // 删掉最后一条会恢复默认图标集，所以这里没有"删空后无法恢复"的风险
    // isItemDeletable() 已经保证下标有效，且两行之间没有事件循环，模型不会变
    QList<core::DockItem> items = m_context.model.items();
    const core::DockItem item = items.at(index);
    // 删掉的正是列表菜单对应的那条：菜单必须一起收起，否则它会带着一个已不存在的 id
    // 一直留着，放大与自动隐藏也就一直不恢复
    if (!m_context.folderMenuId.isEmpty() && item.id == m_context.folderMenuId)
    {
        m_callbacks.closeFolderMenu();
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
    m_callbacks.showTransientHint(restoredDefaults ? dockTr("已删除最后一项，已恢复默认图标")
                                                   : dockTr("已从 Dock 删除「%1」").arg(item.name));
}

void DockSystemActions::applyItems(QList<core::DockItem> items, bool iconsChanged)
{
    m_context.model.setItems(std::move(items));
    m_callbacks.saveItems();
    m_callbacks.updateScreenGeometry();
    if (iconsChanged)
    {
        m_callbacks.warmIconCache();
    }
    m_context.window.update();
}

void DockSystemActions::launchItem(const core::DockItem& item, qsizetype index)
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
            m_callbacks.showOrCreateWidget(type, true);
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

void DockSystemActions::openTarget(const core::DockItem& item)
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
        m_callbacks.showTransientHint(openError);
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

void DockSystemActions::openFolderEntry(const core::DockItem& item, qsizetype index)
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
    // 这一步改由 openAt() 的 stateChanged(true) 在槽里做，见 onFolderMenuStateChanged()
    // 拖入菜单的路径只负责交回来：写 DockModel 的地方仍然只有本类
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

void DockSystemActions::addChildItem(qsizetype folderIndex)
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

void DockSystemActions::removeChildItem(qsizetype folderIndex)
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

void DockSystemActions::refreshFolderMenu(qsizetype folderIndex)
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

// ---- 启动台与应用中心入口 ----

void DockSystemActions::openLaunchPad()
{
    // Alt+Q / 菜单项都是切换语义：已经在显示就关掉，避免「只能开不能关」
    if (m_context.launchPad.isActive())
    {
        m_context.launchPad.close();
        return;
    }
    // 打开启动台期间不允许 dock 自动隐藏：启动台会铺满光标所在屏幕，鼠标必然离开 dock。
    // 真正的占用判断在延迟隐藏里查 launchPad.isActive()，这里只取消待执行的隐藏
    m_context.visibility.cancelHide();
    m_context.launchPad.open();
}

void DockSystemActions::openLaunchPadForDiagnostics()
{
    openLaunchPad();
}

void DockSystemActions::openAppCenterForLaunchPad()
{
    // 与 dock 的「应用中心」是同一个对话框：只是选中的条目交给启动台而不是 dock。
    // 对话框保持打开，用户可以连续添加多个；每次选择立即落盘并刷新启动台
    AppCenterDialog dialog(m_context.skin.skin(), &m_context.window);
    QObject::connect(&dialog, &AppCenterDialog::itemChosen, &m_context.window,
                     [this](const core::DockItem& item)
                     {
                         // 分隔符 /
                         // 内建功能没有可启动目标，加进启动台也点不开：给一条提示而不是静默丢弃
                         if (!m_context.launchPad.addFromDockItem(item))
                         {
                             m_callbacks.showTransientHint(
                                 dockTr("「%1」没有可启动目标，不能加入启动台").arg(item.name));
                         }
                     });
    // 小部件是桌面窗口，不是可启动条目：从启动台入口进来时直接说明，不静默忽略
    QObject::connect(
        &dialog, &AppCenterDialog::widgetChosen, &m_context.window,
        [this](const QString&)
        {
            m_callbacks.showTransientHint(dockTr("小部件不能加入启动台，请从 dock 的添加菜单添加"));
        });
    dialog.exec();
}

void DockSystemActions::emptyRecycleBin()
{
    // 系统确认框是模态的，期间不能自动隐藏，否则确认框的父窗口会滑出屏幕
    ModalScope modal(m_context.visibility, m_callbacks.scheduleHideUnlessUnderMouse);
    m_context.visibility.cancelHide();

    QString error;
    if (!win::emptyRecycleBin(m_context.window.winId(), true, &error))
    {
        // 用户点「否」也走这里，只记日志不弹错误
        qCInfo(lcDock) << "empty recycle bin not completed:" << error;
    }
    m_context.recycleBin.refresh();
}

// ---- 文件夹列表菜单回调 ----

void DockSystemActions::onFolderMenuStateChanged(bool active)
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

void DockSystemActions::onFolderMenuChildAdd()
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

void DockSystemActions::onFolderMenuChildEdit(const QString& childId)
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

void DockSystemActions::onFolderMenuChildRemove(const QString& childId)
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

void DockSystemActions::onFolderMenuChildMove(const QString& childId, qint32 delta)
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

void DockSystemActions::onFolderMenuChildReveal(const QString& childId)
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

// ---- 桌面图标 ----

void DockSystemActions::toggleDesktopIcons()
{
    QString error;
    const std::optional<bool> visible = m_context.desktopIcons.isVisible(&error);
    if (!visible.has_value())
    {
        // nullopt = 查询失败（资源管理器未运行 / COM 不可用），与「当前是隐藏的」是两件事：
        // 拿不到状态时任何翻转都是猜（可能把用户想要的「显示」变成再隐藏一次），只提示不动作
        qCWarning(lcDock).noquote() << "query desktop icons failed:" << error;
        m_callbacks.showTransientHint(dockTr("读取桌面图标状态失败：%1").arg(error));
        return;
    }
    const win::DesktopIconsSetResult result =
        m_context.desktopIcons.setVisible(!visible.value(), &error);
    if (result == win::DesktopIconsSetResult::Failed)
    {
        qCWarning(lcDock).noquote() << "toggle desktop icons failed:" << error;
        m_callbacks.showTransientHint(dockTr("切换桌面图标失败：%1").arg(error));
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
        m_callbacks.showTransientHint(dockTr("桌面图标已切换，但未能记录状态：%1").arg(error));
    }
}

void DockSystemActions::updateDesktopIconsPreference(bool hidden)
{
    if (m_context.model.loadFailed() || m_context.model.settings().desktopIconsHidden == hidden)
    {
        return;
    }
    core::DockSettings settings = m_context.model.settings();
    settings.desktopIconsHidden = hidden;
    m_context.model.setSettings(settings);
    // 立即落盘而不是走防抖：退出 / 注销路径上事件循环可能很快就结束，300ms 的定时器
    // 来不及触发；Alt+I 是低频操作，多写一次配置的代价可以接受
    QString error;
    if (!m_context.model.save(&error))
    {
        qCWarning(lcDock).noquote() << "save desktop icons preference failed:" << error;
    }
}

bool DockSystemActions::applyDesktopIconsPreference(QStringView trigger)
{
    if (m_context.model.loadFailed())
    {
        // 配置没加载成功时模型里是默认值（false），按它判断会误判用户意图；
        // DockModel::save() 也拒绝写盘，整段跳过
        qCWarning(lcDock).noquote()
            << "skip desktop icons preference at" << trigger << ": config not loaded";
        return false;
    }
    if (!m_context.model.settings().desktopIconsHidden)
    {
        return true;
    }

    QString error;
    const std::optional<bool> visible = m_context.desktopIcons.isVisible(&error);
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

    const win::DesktopIconsSetResult result = m_context.desktopIcons.setVisible(false, &error);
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

bool DockSystemActions::restoreHiddenDesktopIcons(QStringView trigger)
{
    QString error;
    switch (m_context.desktopIcons.restoreIfHiddenByDock(&error))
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
                if (m_context.model.settings().desktopIconsHidden)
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

qsizetype DockSystemActions::childIndexById(const QList<core::DockChildItem>& children,
                                            const QString& id)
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

}  // namespace my_dock::ui
