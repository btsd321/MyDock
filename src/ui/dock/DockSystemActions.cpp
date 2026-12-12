/**
 * @file   DockSystemActions.cpp
 * @brief  DockSystemActions 的实现：条目命令与设置，以及四个协作者入口的转发。
 *
 * @note 只在 GUI 线程调用：对话框、菜单、shell 与注册表操作都要求 GUI / STA 线程。
 */
#include <QCoreApplication>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QObject>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>
#include <QWidget>
#include <utility>

#include "core/DockModel.hpp"
#include "core/ItemClassTraits.hpp"
#include "core/PathText.hpp"
#include "render/SkinManager.hpp"
#include "ui/dialogs/AppCenterDialog.hpp"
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

}  // namespace

/**
 * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
 * @param context 协作者集合。
 */
DockSystemActions::DockSystemActions(Context context)
    : m_context(context),
      m_powerActions(DockPowerActions::Context{m_context.model, m_context.window,
                                               m_context.visibility, m_context.skin}),
      m_desktopIconsController(
          DockDesktopIconsController::Context{m_context.model, m_context.desktopIcons}),
      m_folderMenuController(DockFolderMenuController::Context{
          m_context.model, m_context.window, m_context.folderMenu, m_context.folderMenuId,
          m_context.visibility, m_context.skin, m_context.icons}),
      m_settingsDialogs(DockSettingsDialogs::Context{
          m_context.model, m_context.window, m_context.folderMenu, m_context.visibility,
          m_context.skin, m_context.icons, m_powerActions})
{
}

/**
 * @brief 注入窗口动作回调（构造后设置一次）。
 * @param callbacks 回调集合。
 */
void DockSystemActions::setCallbacks(Callbacks callbacks)
{
    m_callbacks = std::move(callbacks);
    // 三个协作者各取自己需要的那几条回调：都转发到窗口注入的同一条实现
    DockPowerActions::Callbacks powerCallbacks;
    powerCallbacks.endPress = [this]()
    {
        m_callbacks.endPress();
    };
    powerCallbacks.scheduleHideUnlessUnderMouse = [this]()
    {
        m_callbacks.scheduleHideUnlessUnderMouse();
    };
    powerCallbacks.actionIcon = [this](MenuAction action)
    {
        return m_callbacks.actionIcon(action);
    };
    powerCallbacks.showTransientHint = [this](const QString& text)
    {
        m_callbacks.showTransientHint(text);
    };
    m_powerActions.setCallbacks(std::move(powerCallbacks));

    // 桌面图标控制器只需要一条提示通道：转发到窗口注入的同一条非模态提示
    DockDesktopIconsController::Callbacks desktopIconsCallbacks;
    desktopIconsCallbacks.showTransientHint = [this](const QString& text)
    {
        m_callbacks.showTransientHint(text);
    };
    m_desktopIconsController.setCallbacks(std::move(desktopIconsCallbacks));

    // 文件夹列表菜单控制器取列表菜单要用的那几条：全部转发到窗口注入的同一条实现；
    // openTarget 是「空 children 退回打开 target」的出口，实现仍在本类
    DockFolderMenuController::Callbacks folderMenuCallbacks;
    folderMenuCallbacks.scheduleHide = [this]()
    {
        m_callbacks.scheduleHide();
    };
    folderMenuCallbacks.saveItems = [this]()
    {
        m_callbacks.saveItems();
    };
    folderMenuCallbacks.closeFolderMenu = [this]()
    {
        m_callbacks.closeFolderMenu();
    };
    folderMenuCallbacks.folderMenuPathsDropped = [this](const QStringList& paths)
    {
        m_callbacks.folderMenuPathsDropped(paths);
    };
    folderMenuCallbacks.cursorOverDock = [this]()
    {
        return m_callbacks.cursorOverDock();
    };
    folderMenuCallbacks.freezeMagnify = [this]()
    {
        m_callbacks.freezeMagnify();
    };
    folderMenuCallbacks.resetMagnify = [this]()
    {
        m_callbacks.resetMagnify();
    };
    folderMenuCallbacks.frameItemRect = [this](qsizetype index)
    {
        return m_callbacks.frameItemRect(index);
    };
    folderMenuCallbacks.itemIndexById = [this](const QString& id)
    {
        return m_callbacks.itemIndexById(id);
    };
    folderMenuCallbacks.dockEdge = [this]()
    {
        return m_callbacks.dockEdge();
    };
    folderMenuCallbacks.openTarget = [this](const core::DockItem& item)
    {
        openTarget(item);
    };
    m_folderMenuController.setCallbacks(std::move(folderMenuCallbacks));

    // 应用中心与设置窗口取隐藏排队、帧率、全局热键注册 / 释放、设置应用、工作区预留、
    // 悬停、唤出、去抖落盘、小部件显隐与提示：全部转发到窗口注入的同一条实现；
    // applyItems 是条目写回的统一出口，实现仍在本类
    DockSettingsDialogs::Callbacks settingsCallbacks;
    settingsCallbacks.applyItems = [this](QList<core::DockItem> items, bool iconsChanged)
    {
        applyItems(std::move(items), iconsChanged);
    };
    settingsCallbacks.showOrCreateWidget = [this](widgets::WidgetType type, bool toggleVisibility)
    {
        return m_callbacks.showOrCreateWidget(type, toggleVisibility);
    };
    settingsCallbacks.showTransientHint = [this](const QString& text)
    {
        m_callbacks.showTransientHint(text);
    };
    settingsCallbacks.scheduleHideUnlessUnderMouse = [this]()
    {
        m_callbacks.scheduleHideUnlessUnderMouse();
    };
    settingsCallbacks.applyFrameRate = [this](qint32 fps)
    {
        m_callbacks.applyFrameRate(fps);
    };
    settingsCallbacks.releaseGlobalHotkeys = [this]()
    {
        m_callbacks.releaseGlobalHotkeys();
    };
    settingsCallbacks.registerGlobalHotkeys = [this]()
    {
        m_callbacks.registerGlobalHotkeys();
    };
    settingsCallbacks.applySettings = [this]()
    {
        m_callbacks.applySettings();
    };
    settingsCallbacks.refreshWorkAreaReservation = [this]()
    {
        m_callbacks.refreshWorkAreaReservation();
    };
    settingsCallbacks.updateHover = [this](qsizetype index)
    {
        m_callbacks.updateHover(index);
    };
    settingsCallbacks.revealIfAutoHideTurnedOff = [this](bool autoHideBefore)
    {
        m_callbacks.revealIfAutoHideTurnedOff(autoHideBefore);
    };
    settingsCallbacks.scheduleSettingsSave = [this]()
    {
        m_callbacks.scheduleSettingsSave();
    };
    m_settingsDialogs.setCallbacks(std::move(settingsCallbacks));
}

// ---- 应用中心、图标设置与 Dock 设置 ----
// 实现都在 DockSettingsDialogs；这里只转发 DockWindow 仍在调用的入口

/**
 * @brief 打开应用中心：选中的条目追加进 dock，选中的小部件应用改为请求宿主建窗口。
 * @note 对话框保持打开，用户可以连续添加多个图标；每次选择立即写入配置并应用。
 */
void DockSystemActions::openAppCenter()
{
    m_settingsDialogs.openAppCenter();
}

/**
 * @brief 弹出「图标设置」对话框，保存后写回 dock.json 并刷新图标。
 * @param index 条目下标；越界直接返回。
 */
void DockSystemActions::openIconSettings(qsizetype index)
{
    m_settingsDialogs.openIconSettings(index);
}

/**
 * @brief 弹出「Dock 设置」窗口；改动即时落盘并应用。
 * @note 设置窗口已开着时直接返回：它由全局热键打开，模态嵌套事件循环里仍会再次触发。
 */
void DockSystemActions::openDockSettings()
{
    m_settingsDialogs.openDockSettings();
}

// ---- 电源与系统设置 ----
// 实现都在 DockPowerActions；这里只转发 DockWindow 仍在调用的入口

void DockSystemActions::showPowerMenu()
{
    m_powerActions.showPowerMenu();
}

void DockSystemActions::performPowerTarget(const QString& target, const QString& label)
{
    m_powerActions.performPowerTarget(target, label);
}

void DockSystemActions::openSystemSettings()
{
    m_powerActions.openSystemSettings();
}

// ---- 开机自启 ----
// 实现都在 DockPowerActions；这里只转发 DockWindow 与 main() 仍在调用的入口

bool DockSystemActions::syncAutoStart(QString* error)
{
    return m_powerActions.syncAutoStart(error);
}

bool DockSystemActions::adoptInstallerOptions(QString* error)
{
    return m_powerActions.adoptInstallerOptions(error);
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

// ---- 文件夹列表菜单 ----
// 实现都在 DockFolderMenuController；这里只转发 DockWindow 与 launchItem() 仍在调用的入口

/**
 * @brief 打开 / 收起 Folder 条目对应的列表菜单。
 * @param item Folder 条目。
 * @param index 条目在主列表中的下标，用于定位弹出锚点。
 */
void DockSystemActions::openFolderEntry(const core::DockItem& item, qsizetype index)
{
    m_folderMenuController.openFolderEntry(item, index);
}

/**
 * @brief 弹出「添加子条目」对话框，成功后写入 dock.json 并刷新。
 * @param folderIndex Folder 条目在主列表中的下标。
 */
void DockSystemActions::addChildItem(qsizetype folderIndex)
{
    m_folderMenuController.addChildItem(folderIndex);
}

/**
 * @brief 弹出「删除子条目」子菜单，选中后写入 dock.json 并刷新。
 * @param folderIndex Folder 条目在主列表中的下标。
 */
void DockSystemActions::removeChildItem(qsizetype folderIndex)
{
    m_folderMenuController.removeChildItem(folderIndex);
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

// ---- 桌面图标 ----
// 实现都在 DockDesktopIconsController；这里只转发 DockWindow 仍在调用的入口

void DockSystemActions::toggleDesktopIcons()
{
    m_desktopIconsController.toggleDesktopIcons();
}

bool DockSystemActions::applyDesktopIconsPreference(QStringView trigger)
{
    return m_desktopIconsController.applyDesktopIconsPreference(trigger);
}

bool DockSystemActions::restoreHiddenDesktopIcons(QStringView trigger)
{
    return m_desktopIconsController.restoreHiddenDesktopIcons(trigger);
}

}  // namespace my_dock::ui
