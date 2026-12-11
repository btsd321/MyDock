/**
 * @file   DockWindowDesktopIcons.cpp
 * @brief   DockWindow 的桌面图标开关：切换、偏好写入与隐藏恢复。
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

}  // namespace my_dock::ui
