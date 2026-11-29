/**
 * @file   LaunchPadBackdrop.cpp
 * @brief  背景位图缓存与生成的实现（契约见头文件）。
 */
#include <QLoggingCategory>

#include "ui/launchpad/LaunchPadBackdrop.hpp"
#include "win/system/DesktopWallpaper.hpp"

Q_LOGGING_CATEGORY(lcLaunchPadBackdrop, "mydock.launchpad.backdrop")

namespace my_dock::ui
{
bool LaunchPadBackdrop::refresh(const LaunchPadBackdropRequest& request)
{
    if (request.path.isEmpty() || request.logicalSize.isEmpty())
    {
        m_pixmap = QPixmap();
        m_key.clear();
        // 「只告警一次」按壁纸算：请求无效时复位，换一张坏壁纸还能再提醒一次
        m_failureLogged = false;
        return false;
    }

    // 用显式拼接而不是链式 arg()：路径里若含 "%2" 这类占位符，链式替换会二次展开、键错乱
    QString key = request.path;
    key += QLatin1Char('|');
    key += QString::number(request.logicalSize.width());
    key += QLatin1Char('x');
    key += QString::number(request.logicalSize.height());
    key += QStringLiteral("|blur=");
    key += QString::number(request.blur);
    key += QStringLiteral("|dpr=");
    key += QString::number(qRound(request.devicePixelRatio * 100.0));
    if (!m_pixmap.isNull() && key == m_key)
    {
        return false;
    }

    const QPixmap rendered = win::renderWallpaper(request.path, request.logicalSize,
                                                  request.devicePixelRatio, request.blur);
    if (rendered.isNull())
    {
        // 失败不落缓存键：文件被占用或临时不可读时，下次 resize / show 还能重试。
        // 警告只打一次，避免每次重试都刷日志
        m_pixmap = QPixmap();
        m_key.clear();
        if (!m_failureLogged)
        {
            m_failureLogged = true;
            qCWarning(lcLaunchPadBackdrop) << "wallpaper unavailable:" << request.path;
        }
        return true;
    }

    m_pixmap = rendered;
    m_key = key;
    m_failureLogged = false;
    return true;
}

const QPixmap& LaunchPadBackdrop::pixmap() const
{
    return m_pixmap;
}

const QString& LaunchPadBackdrop::key() const
{
    return m_key;
}

bool LaunchPadBackdrop::isNull() const
{
    return m_pixmap.isNull();
}
}  // namespace my_dock::ui
