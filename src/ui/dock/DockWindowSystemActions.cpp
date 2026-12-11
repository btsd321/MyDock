/**
 * @file   DockWindowSystemActions.cpp
 * @brief   DockWindow 的系统动作：打开目标、系统设置、电源与开机自启。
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
