/**
 * @file   PlatformNativeBridge.cpp
 * @brief  PlatformNativeBridge 的实现：唯一 include qpa 私有头的地方。
 */
#include <QGuiApplication>
#include <QWindow>

#include <qpa/qplatformnativeinterface.h>

#include "ui/launchpad/PlatformNativeBridge.hpp"

namespace my_dock::ui
{
void* platformWindowResource(QWindow* qwindow, const char* name)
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
    return native->nativeResourceForWindow(QByteArray(name), qwindow);
}
}  // namespace my_dock::ui
