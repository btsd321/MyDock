/**
 * @file   DockPowerActions.cpp
 * @brief  DockPowerActions 的实现：电源菜单与单个电源动作、Windows 设置入口、开机自启对账。
 *
 * @note 只在 GUI 线程调用：菜单、消息框与注册表操作都要求 GUI 线程。
 */
#include <QAction>
#include <QCoreApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QLoggingCategory>
#include <QMenu>
#include <QMessageBox>
#include <QUrl>
#include <QWidget>
#include <array>
#include <utility>

#include "core/DockModel.hpp"
#include "render/SkinManager.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/dock/DockPowerActions.hpp"
#include "ui/dock/DockVisibilityController.hpp"
#include "ui/dock/ModalScope.hpp"
#include "win/system/AutoStart.hpp"
#include "win/system/InstallerOptions.hpp"
#include "win/system/PowerActions.hpp"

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
DockPowerActions::DockPowerActions(Context context) : m_context(context)
{
}

/**
 * @brief 注入窗口动作回调（构造后设置一次）。
 * @param callbacks 回调集合。
 */
void DockPowerActions::setCallbacks(Callbacks callbacks)
{
    m_callbacks = std::move(callbacks);
}

/**
 * @brief 弹出电源菜单（锁定 / 睡眠 / 注销 / 重启 / 关机）。
 * @note 菜单与随后可能弹出的确认框、失败提示都走 `ModalScope`，期间 dock 不自动隐藏。
 * @note 重启与关机在真正执行前会二次确认。
 */
void DockPowerActions::showPowerMenu()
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
    // 否则对话框的父窗口会滑出屏幕：ModalScope 覆盖整段交互，末尾才交还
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

/**
 * @brief 执行应用中心电源条目指定的动作。
 * @param target 稳定动作键：lock / sleep / signout / restart / shutdown。
 * @param label 条目显示名，用于确认框与失败提示。
 * @note 重启与关机执行前二次确认；未识别的 target 直接忽略。
 */
void DockPowerActions::performPowerTarget(const QString& target, const QString& label)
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

/**
 * @brief 打开 Windows 设置（`ms-settings:`）。
 * @note 打不开时给一条非模态提示，否则「点了没反应」和失败在视觉上没有区别。
 */
void DockPowerActions::openSystemSettings()
{
    if (!QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:"))))
    {
        qCWarning(lcDock) << "open system settings failed";
        m_callbacks.showTransientHint(dockTr("打开 Windows 设置失败"));
    }
}

/**
 * @brief 让注册表里的自启动项与当前设置一致（启动时与打开设置窗口前各调用一次）。
 * @param error 可选错误输出，失败时的中文原因。
 * @return 配置为开且写入成功、或配置为关且删除成功（本来就没有也算）返回 true；
 *         注册表读写失败或配置未加载成功返回 false。
 * @note 主要用途是「程序换过目录」后把注册表里的旧路径改写成当前 exe；配置为关时
 *       顺便清掉遗留值。配置文件读失败时**不做任何改动**。
 */
bool DockPowerActions::syncAutoStart(QString* error)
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

/**
 * @brief 采纳 MSI 安装向导写入的一次性自启动选项（`InstallerAutoStart`）。
 * @param error 可选错误输出，采纳失败时的中文原因。
 * @return 没有该值、采纳成功或丢弃了无效值时返回 true；配置未加载成功或读值 /
 *         落盘 / 删值失败返回 false。
 * @note 启动时必须在 `syncAutoStart()` 之前调用：否则对账会按配置里的旧值删掉安装器
 *       刚写的 Run 值。配置读失败时既不采纳也不删除注册表值。
 */
bool DockPowerActions::adoptInstallerOptions(QString* error)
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

}  // namespace my_dock::ui
