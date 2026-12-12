/**
 * @file   DockWindowHost.cpp
 * @brief  小部件宿主与全局热键：信号接线、宿主状态消费与快捷键动作。
 *
 * @details
 * `DockWindow` 按职责拆成多个编译单元，本文件覆盖「dock 与外部进程 / 系统热键」的边界：
 * `WidgetHostSupervisor` 的信号接线与状态映射、皮肤转发、小部件的新建与显隐、
 * `GlobalHotkey` 的注册与动作分派（Alt+D / Alt+Q / Alt+W / Alt+I / Alt+T）。
 *
 * @warning `paintEvent`、悬停与布局路径一律不得调用这里的命令入口，
 *          否则会在绘制回调里排队等套接字响应或引发事件风暴。
 */

#include <QCursor>
#include <QJsonObject>
#include <QKeySequence>
#include <QTimer>
#include <QToolTip>
#include <algorithm>

#include "ui/dock/DockWindow.hpp"
#include "ui/dock/DockWindow_p.hpp"

namespace my_dock::ui
{

void DockWindow::connectHostSignals()
{
    connect(&d->m_widgetHost.supervisor(), &widgets::WidgetHostSupervisor::hostStateChanged, this,
            &DockWindow::onHostStateChanged);
    connect(&d->m_widgetHost.supervisor(), &widgets::WidgetHostSupervisor::hostReady, this,
            &DockWindow::onHostReady);
    connect(&d->m_widgetHost.supervisor(), &widgets::WidgetHostSupervisor::instancesChanged, this,
            &DockWindow::onWidgetInstancesChanged);
    connect(&d->m_widgetHost.supervisor(), &widgets::WidgetHostSupervisor::instanceQuarantined,
            this, &DockWindow::onInstanceQuarantined);

    // 其余四类默认只写日志：dock 正在被使用，弹窗会打断操作（契约 §4「dock 始终可用」）。
    // 唯一例外是 widget.add 失败：用非模态提示条告诉用户原因，否则点小部件像没反应
    connect(&d->m_widgetHost.supervisor(), &widgets::WidgetHostSupervisor::hostError, this,
            [](const QString& message)
            {
                qCWarning(lcDock).noquote() << "widget host error:" << message;
            });
    connect(&d->m_widgetHost.supervisor(), &widgets::WidgetHostSupervisor::commandFailed, this,
            [this](const QString& method, const QString& errorCode, const QString& message)
            {
                // widget.add 失败时清掉在途标记：该类型下一次点击要能重试，
                // 否则「宿主未就绪时点一次」会让这个类型永久建不出来
                if (method == widgets::methodName(widgets::WidgetMethod::WidgetAdd))
                {
                    d->m_widgetHost.clearPendingAdds();
                }
                qCWarning(lcDock).noquote()
                    << "widget host command failed:" << method << errorCode << message;
                if (method == widgets::methodName(widgets::WidgetMethod::WidgetAdd))
                {
                    const QString reason = message.trimmed();
                    showTransientHint(reason.isEmpty() ? tr("添加小部件失败")
                                                       : tr("添加小部件失败：%1").arg(reason));
                }
            });
    connect(
        &d->m_widgetHost.supervisor(), &widgets::WidgetHostSupervisor::widgetAdded, this,
        [this](widgets::WidgetType type, const QString& instanceId)
        {
            d->m_widgetHost.finishAdd(type);
            qCInfo(lcDock) << "widget added" << widgets::widgetTypeName(type) << instanceId;
            // 新窗口在桌面最底层，可能被前台窗口挡住：至少给一条成功提示
            showTransientHint(tr("已添加「%1」小部件").arg(widgets::widgetTypeDisplayName(type)));
        });
    connect(&d->m_widgetHost.supervisor(), &widgets::WidgetHostSupervisor::widgetConfigured, this,
            [](const QString& instanceId, const QJsonObject& settings)
            {
                qCDebug(lcDock) << "widget configured" << instanceId << settings;
            });
}

void DockWindow::startHostAndHotkeys()
{
    if (d->m_widgetHost.isStarted())
    {
        return;
    }
    d->m_widgetHost.markStarted();

    // 热键先注册：即使宿主程序缺失或起不来，dock 自己的 7 个动作也必须能用
    registerGlobalHotkeys();

    if (!d->m_widgetHost.autoStart())
    {
        qCInfo(lcDock) << "widget host auto start disabled";
        return;
    }
    d->m_widgetHost.supervisor().start();
}

void DockWindow::registerGlobalHotkeys()
{
    // 改键后旧组合必须立刻释放：留着会让新组合与自己冲突，也会继续吞掉系统按键
    d->m_hotkeys->unregisterAll();

    const core::HotkeySettings& keys = d->m_model.settings().hotkeys;
    for (const win::HotkeyAction action : win::allHotkeyActions())
    {
        const QString text = win::hotkeyText(keys, action).trimmed();
        // 空串表示禁用该动作，是合法配置（契约 §9）。空序列照样走一次 registerHotkey()：
        // 它不等于「什么都不做」——注销旧注册失败时会如实返回 false（那个热键仍在系统里
        // 独占按键），不能静默当成「已禁用」
        const QKeySequence sequence =
            text.isEmpty() ? QKeySequence()
                           : QKeySequence::fromString(text, QKeySequence::PortableText);
        QString error;
        if (!d->m_hotkeys->registerHotkey(action, sequence, &error))
        {
            // 与设置窗口快捷键页标红的是同一批信息：被其他程序占用 / 注销失败时只能改键或清空
            qCWarning(lcDock).noquote()
                << "register hotkey failed:" << win::hotkeyActionTitle(action) << text << error;
        }
    }
}

void DockWindow::pushSkinToHost()
{
    const core::DockSettings& settings = d->m_model.settings();
    // 转发的是**用户覆盖值**（-1 = 跟随皮肤），不是皮肤折算后的最终值：
    // 宿主手里有同一份 SkinSpec，自己按同一口径折算，两边才不会各算一份而差半档

    const DockAppearanceState appearance{d->m_skinManager.skin().id, settings.cornerRadius,
                                         settings.opacity};
    d->m_appearance.recordPush(appearance);

    if (!d->m_widgetHost.isReady())
    {
        // 未就绪时发命令只会换回一条 not_ready（ipc::ProtocolChannel 对每条请求都回失败）；
        // 握手完成后由 onHostReady() 补发一次，宿主起来拿到的就是当前皮肤
        return;
    }
    d->m_widgetHost.supervisor().setSkin(appearance.skinId, appearance.cornerRadius,
                                         appearance.opacity);
}

namespace
{
/**
 * @brief 把监督者的状态映射成缓存自己的状态枚举。
 * @param state `WidgetHostSupervisor` 的状态。
 * @return 缓存侧状态。
 */
DockWidgetHost::HostState toHostCacheState(widgets::WidgetHostSupervisor::HostState state)
{
    switch (state)
    {
        case widgets::WidgetHostSupervisor::HostState::Stopped:
            return DockWidgetHost::HostState::Stopped;
        case widgets::WidgetHostSupervisor::HostState::Starting:
            return DockWidgetHost::HostState::Starting;
        case widgets::WidgetHostSupervisor::HostState::Ready:
            return DockWidgetHost::HostState::Ready;
        case widgets::WidgetHostSupervisor::HostState::Restarting:
            return DockWidgetHost::HostState::Restarting;
        case widgets::WidgetHostSupervisor::HostState::GaveUp:
            return DockWidgetHost::HostState::GaveUp;
    }
    return DockWidgetHost::HostState::Stopped;
}
}  // namespace

void DockWindow::onHostStateChanged(widgets::WidgetHostSupervisor::HostState state)
{
    d->m_widgetHost.setState(toHostCacheState(state));
    qCInfo(lcDock) << "widget host state" << widgets::hostStateName(state);

    if (state != widgets::WidgetHostSupervisor::HostState::GaveUp)
    {
        return;
    }
    // 已停止重启：进程都没了，缓存下来的实例、隔离原因与在途 widget.add 都不可信。
    // 留着会让 Alt+W 以为「还有小部件该显示」而发出一条必然失败的命令，
    // 在途登记也会让该类型此后无法再建
    d->m_widgetHost.clearAll();
}

void DockWindow::onHostReady(qint32 pid, QStringList widgetTypes)
{
    qCInfo(lcDock) << "widget host ready, pid" << pid << "types" << widgetTypes;
    // 顺序：先皮肤再实例。宿主建窗口时就要用当前皮肤，否则第一批实例的第一帧是默认皮肤
    pushSkinToHost();
    d->m_widgetHost.supervisor().widgetList();
}

void DockWindow::onWidgetInstancesChanged(const QList<widgets::WidgetInstance>& instances)
{
    d->m_widgetHost.setInstances(instances);
    qCDebug(lcDock) << "widget instances updated" << instances.size();
}

void DockWindow::onInstanceQuarantined(const QString& instanceId, const QString& reason)
{
    d->m_widgetHost.recordQuarantined(instanceId, reason);
    qCWarning(lcDock).noquote() << "widget instance quarantined:" << instanceId << reason;
}

void DockWindow::onHotkeyActivated(win::HotkeyAction action)
{
    // 信号来自原生事件过滤器（WM_HOTKEY 分发）：在里面同步弹菜单或模态框会重入消息循环，
    // 因此统一推迟到下一轮事件循环再执行
    QTimer::singleShot(0, this,
                       [this, action]()
                       {
                           performHotkeyAction(action);
                       });
}

void DockWindow::performHotkeyAction(win::HotkeyAction action)
{
    switch (action)
    {
        case win::HotkeyAction::ToggleDock:
            toggleDockVisibility();
            return;
        case win::HotkeyAction::LaunchPad:
            openLaunchPad();
            return;
        case win::HotkeyAction::ToggleWidgets:
            toggleWidgetsVisibility();
            return;
        case win::HotkeyAction::ToggleDesktopIcons:
            toggleDesktopIcons();
            return;
        case win::HotkeyAction::PowerMenu:
            showPowerMenu();
            return;
        case win::HotkeyAction::SystemSettings:
            openSystemSettings();
            return;
        case win::HotkeyAction::OpenSettings:
            openDockSettings();
            return;
    }
    qCWarning(lcDock) << "no action for hotkey" << static_cast<qint32>(action);
}

void DockWindow::toggleDockVisibility()
{
    // 复用现有的滑出 / 唤出逻辑（含 AppBar 与几何同步），不另写一套位移动画
    if (d->m_visibility.isHidden())
    {
        cancelHide();
        showDock();
        // 快捷键唤出是明确的「我要看见它」：这里**不排**一次自动隐藏。
        // 光标通常不在 dock 上，排了就变成「弹出 → 450ms 后自己滑下去」，
        // 用户看到的是「按 Alt+D 之后 dock 闪一下就没了」。收起仍由正常路径负责：
        // 光标离开 dock、再按一次快捷键、或菜单里的「隐藏Dock」
        return;
    }
    // 用户主动隐藏：记下来，关掉自动隐藏时不要把这种隐藏一起恢复
    d->m_visibility.setUserHidden(true);
    hideDock();
}

void DockWindow::toggleWidgetsVisibility()
{
    if (!d->m_widgetHost.isReady())
    {
        // 非模态提示：用户可能正连着按快捷键，弹窗必须让位
        showTransientHint(tr("小部件宿主未运行"));
        return;
    }
    if (d->m_widgetHost.instances().isEmpty())
    {
        showTransientHint(tr("还没有添加小部件"));
        return;
    }

    // 取反语义由 dock 决定（契约 §3）：全部可见 → 隐藏，否则 → 显示
    const bool showAll = !d->m_widgetHost.allVisible();
    d->m_widgetHost.supervisor().setAllVisible(showAll);
    qCInfo(lcDock) << "toggle all widgets visible:" << showAll;
}

bool DockWindow::showOrCreateWidget(widgets::WidgetType type, bool toggleVisibility)
{
    // 单实例语义（内置小部件默认）：同类型已存在就复用并显示，不再新建
    // 显隐切换（菜单/热键）取反，应用中心的「添加」只确保可见
    if (const widgets::WidgetInstance* existing = d->m_widgetHost.findVisibleCandidate(type))
    {
        d->m_widgetHost.supervisor().widgetSetVisible(existing->id,
                                                      toggleVisibility ? !existing->visible : true);
        return true;
    }

    // 只有 m_widgetInstances 还不够：宿主推 widget.changed 之前那里看不到刚请求的实例，
    // 连点两次会发两条 widget.add，真的建出两个同类型窗口
    if (!d->m_widgetHost.beginAdd(type))
    {
        qCDebug(lcDock) << "widget add already pending:" << widgets::widgetTypeName(type);
        return false;
    }
    d->m_widgetHost.supervisor().widgetAdd(type);
    return false;
}

bool DockWindow::allWidgetsVisible() const
{
    return d->m_widgetHost.allVisible();
}

void DockWindow::showTransientHint(const QString& text)
{
    qCInfo(lcDock).noquote() << "hint:" << text;
    QToolTip::showText(QCursor::pos(), text, this);
}

}  // namespace my_dock::ui
