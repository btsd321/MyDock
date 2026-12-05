/**
 * @file   RunningMatch.cpp
 * @brief  运行指示纯逻辑的实现。
 *
 * @details
 * 规则说明见头文件。这里刻意只用 QString / QDir 的纯字符串能力，
 * 不访问文件系统，保证单测可以在任何机器上稳定运行。
 */
#include <QDir>
#include <QStringList>

#include "core/RunningMatch.hpp"

namespace my_dock::core
{
const QStringList& shellWindowClasses()
{
    static const QStringList classes = {
        QStringLiteral("Progman"),
        QStringLiteral("WorkerW"),
        QStringLiteral("Shell_TrayWnd"),
        QStringLiteral("Shell_SecondaryTrayWnd"),
    };
    return classes;
}

QString processPathKey(const QString& path)
{
    if (path.isEmpty())
    {
        return {};
    }

    QString normalized = QDir::fromNativeSeparators(path);
    // QueryFullProcessImageName 在长路径下可能带 \\?\ 前缀，比较前去掉
    const QString longPathPrefix = QStringLiteral("//?/");
    if (normalized.startsWith(longPathPrefix))
    {
        normalized.remove(0, longPathPrefix.size());
    }
    return QDir::cleanPath(normalized).toCaseFolded();
}

QString processNameKey(const QString& pathKey)
{
    const qsizetype slash = pathKey.lastIndexOf(QLatin1Char('/'));
    return slash < 0 ? pathKey : pathKey.mid(slash + 1);
}

bool isSwitchableWindow(const WindowTraits& traits)
{
    if (!traits.visible || traits.cloaked || !traits.hasTitle)
    {
        return false;
    }
    if (shellWindowClasses().contains(traits.className))
    {
        return false;
    }
    // WS_EX_APPWINDOW 强制进任务栏，优先级高于工具窗口 / 所有者 / 不激活三条排除规则
    if (traits.appWindow)
    {
        return true;
    }
    return !traits.toolWindow && !traits.hasOwner && !traits.noActivate;
}

bool isTargetRunning(const QString& targetKey, const QSet<QString>& runningPathKeys,
                     const QSet<QString>& runningNameKeys, const QString& systemRootKey)
{
    if (targetKey.isEmpty())
    {
        return false;
    }
    if (runningPathKeys.contains(targetKey))
    {
        return true;
    }
    if (systemRootKey.isEmpty() || !targetKey.startsWith(systemRootKey + QLatin1Char('/')))
    {
        return false;
    }
    return runningNameKeys.contains(processNameKey(targetKey));
}
}  // namespace my_dock::core
