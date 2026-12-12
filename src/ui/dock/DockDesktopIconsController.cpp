/**
 * @file   DockDesktopIconsController.cpp
 * @brief  桌面图标显隐的实现：会话隔离的操作集、Alt+I 切换、偏好落盘与按标记恢复。
 *
 * @note 只在 GUI 线程调用：桌面显隐走 STA COM，注册表读写同样要求 GUI 线程。
 */
#include <QCoreApplication>
#include <QLoggingCategory>
#include <QString>
#include <optional>
#include <utility>

#include "core/DockModel.hpp"
#include "ui/dock/DockDesktopIconsController.hpp"
#include "win/shell/DesktopIconsGuard.hpp"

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

/**
 * @brief 本会话用的桌面图标操作集（真实桌面 + 按登录会话隔离的「由 dock 隐藏」标记）。
 * @return 标记值名带当前会话号的操作集；写标记时同时维护不带后缀的契约值，供卸载自定义动作读取。
 * @note 同用户的多个登录会话共用一份 HKCU，值名不带会话号时后启动的会话会清掉前一个会话的标记。
 *       取不到会话号时退回契约值（不做隔离）。只在 GUI 线程调用（桌面操作走 STA COM）。
 */
win::DesktopIconsOps sessionScopedDesktopIconsOps()
{
    const QString session = currentSessionNumber();
    win::DesktopIconsMarkerTarget scoped;
    scoped.valueName = sessionDesktopIconsMarkerValueName(session);
    win::DesktopIconsOps ops = win::systemDesktopIconsOps(scoped);
    if (session.isEmpty())
    {
        // 取不到会话号就没法隔离：直接读写不带后缀的契约值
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

/**
 * @brief 绑定协作者（回调随后由 `setCallbacks()` 注入）。
 * @param context 协作者集合。
 */
DockDesktopIconsController::DockDesktopIconsController(Context context) : m_context(context)
{
}

/**
 * @brief 注入窗口动作回调（构造后设置一次）。
 * @param callbacks 回调集合。
 */
void DockDesktopIconsController::setCallbacks(Callbacks callbacks)
{
    m_callbacks = std::move(callbacks);
}

/**
 * @brief 读取桌面图标当前状态并取反（Alt+I）。
 * @note 查询失败（资源管理器未运行 / COM 不可用）与「当前是隐藏的」是两件事，失败时只提示不动作。
 */
void DockDesktopIconsController::toggleDesktopIcons()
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

/**
 * @brief 把 Alt+I 的当前选择写进设置并立即落盘。
 * @param hidden true 表示 dock 运行期间隐藏桌面图标。
 * @note 立即保存而不是延迟落盘：退出 / 注销路径上事件循环可能很快结束。
 */
void DockDesktopIconsController::updateDesktopIconsPreference(bool hidden)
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

/**
 * @brief 启动时按持久化的 Alt+I 偏好恢复桌面图标的隐藏状态。
 * @param trigger 触发时机（目前为 `startup`），只用于日志。
 * @return 偏好为显示或图标已隐藏时返回 true；配置未加载成功、查询 / 切换失败返回 false。
 */
bool DockDesktopIconsController::applyDesktopIconsPreference(QStringView trigger)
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

/**
 * @brief 桌面图标若是 dock 隐藏的（本会话的注册表标记还在），把它恢复显示。
 * @param trigger 触发时机（`startup` / `close` / `queryEndSession` / `endSession` /
 * `aboutToQuit` 之一），只用于日志。
 * @return 无需恢复、已恢复或图标本来可见时返回 true；恢复失败返回 false（标记保留）。
 * @note 幂等；退出 / 注销路径发现图标已可见时视为用户手动显示过，
 *       清除 `settings.desktopIconsHidden` 偏好。
 */
bool DockDesktopIconsController::restoreHiddenDesktopIcons(QStringView trigger)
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

}  // namespace my_dock::ui
