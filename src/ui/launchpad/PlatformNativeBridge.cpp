/**
 * @file   PlatformNativeBridge.cpp
 * @brief  PlatformNativeBridge 的实现：唯一 include qpa 私有头的地方。
 */
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QWindow>

#include <qpa/qplatformnativeinterface.h>

#include "ui/launchpad/PlatformNativeBridge.hpp"

namespace my_dock::ui
{
namespace
{
/// @brief 把诊断信息追加到 %TEMP%\my_dock-perf\dock-dcomp.log（MYDOCK_DOCK_LOG=1 时）。
void logLine(const QString& text)
{
    if (qEnvironmentVariableIntValue("MYDOCK_DOCK_LOG") != 1)
    {
        return;
    }
    const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("my_dock-perf"));
    QDir().mkpath(dir);
    QFile file(QDir(dir).filePath(QStringLiteral("dock-dcomp.log")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
    {
        file.write(text.toUtf8());
        file.write("\n");
        file.flush();
    }
}
}  // namespace

void* platformWindowResource(void* qwindow, const char* name)
{
    if (qwindow == nullptr || name == nullptr)
    {
        return nullptr;
    }
    QPlatformNativeInterface* native = QGuiApplication::platformNativeInterface();
    if (native == nullptr)
    {
        return nullptr;
    }
    void* result =
        native->nativeResourceForWindow(QByteArray(name), static_cast<QWindow*>(qwindow));
    logLine(
        QStringLiteral("bridge: %1 -> %2").arg(QString::fromLatin1(name)).arg(result != nullptr));
    return result;
}
}  // namespace my_dock::ui
