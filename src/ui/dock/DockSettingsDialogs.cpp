/**
 * @file   DockSettingsDialogs.cpp
 * @brief  DockSettingsDialogs 的实现：应用中心、图标设置、Dock 设置与设置回写。
 *
 * @note 只在 GUI 线程调用：对话框、全局热键与注册表操作都要求 GUI 线程。
 */
#include <QCoreApplication>
#include <QDialog>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QObject>
#include <QWidget>
#include <utility>

#include "core/DockModel.hpp"
#include "render/SkinManager.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/dialogs/AppCenterDialog.hpp"
#include "ui/dialogs/DockSettingsDialog.hpp"
#include "ui/dialogs/IconSettingsDialog.hpp"
#include "ui/dock/DockPowerActions.hpp"
#include "ui/dock/DockSettingsDialogs.hpp"
#include "ui/dock/DockVisibilityController.hpp"
#include "ui/dock/ModalScope.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "win/system/AutoStart.hpp"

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

}  // namespace

/**
 * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
 * @param context 协作者集合。
 */
DockSettingsDialogs::DockSettingsDialogs(Context context) : m_context(context)
{
}

/**
 * @brief 注入窗口动作回调（构造后设置一次）。
 * @param callbacks 回调集合。
 */
void DockSettingsDialogs::setCallbacks(Callbacks callbacks)
{
    m_callbacks = std::move(callbacks);
}

/**
 * @brief 打开应用中心：选中的条目追加进 dock，选中的小部件应用改为请求宿主建窗口。
 * @note 对话框保持打开，用户可以连续添加多个图标；每次选择立即写入配置并应用。
 */
void DockSettingsDialogs::openAppCenter()
{
    // 对话框保持打开：用户可以连续添加多个图标；每次选择立即写入配置并应用
    AppCenterDialog dialog(m_context.skin.skin(), &m_context.window);
    QObject::connect(&dialog, &AppCenterDialog::itemChosen, &m_context.window,
                     [this](const core::DockItem& item)
                     {
                         QList<core::DockItem> items = m_context.model.items();
                         items.append(item);
                         m_callbacks.applyItems(std::move(items), true);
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

/**
 * @brief 弹出「图标设置」对话框，保存后写回 dock.json 并刷新图标。
 * @param index 条目下标；越界直接返回。
 */
void DockSettingsDialogs::openIconSettings(qsizetype index)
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
                m_callbacks.applyItems(std::move(items), true);
                qCInfo(lcDock) << "item settings saved:" << original.name;
            }
        }
    }
}

/**
 * @brief 弹出「Dock 设置」窗口；改动即时落盘并应用。
 * @note 设置窗口已开着时直接返回：它由全局热键打开，模态嵌套事件循环里仍会再次触发。
 */
void DockSettingsDialogs::openDockSettings()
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
    if (!m_context.powerActions.syncAutoStart(&autoStartSyncError))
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

/**
 * @brief 把设置对话框写回的新设置应用到运行中的 dock。
 * @param before 改动前的设置（用来判断「改了什么」并做回滚）。
 * @param dialog 设置对话框（换肤后要同步它自己的配色、自启动失败要回填状态）。
 * @note **前提**：调用方必须先把新设置写进模型（`setSettings(next)`），本函数再读一次模型
 *       当作「改动后」；先调本函数会读到和 @p before 相同的内容而什么都不做。
 * @note 自启动是唯一写注册表的一步，失败会把模型里的值回滚成改动前的；失败时还会从设置
 *       对话框里弹一个模态警告。
 */
void DockSettingsDialogs::applyEditedSettings(const core::DockSettings& before,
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

}  // namespace my_dock::ui
