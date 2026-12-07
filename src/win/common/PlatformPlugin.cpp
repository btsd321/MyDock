/**
 * @file   PlatformPlugin.cpp
 * @brief  PlatformPlugin 的实现：Win32 取模块路径 + 设置 / 清除 QT_QPA_PLATFORM。
 */
#include <QByteArray>
#include <QFileInfo>
#include <QString>

#include <windows.h>

#include "win/common/PlatformPlugin.hpp"

namespace my_dock::win
{
namespace
{
/**
 * @brief 命令行里是否显式指定了 `-platform`。
 * @param argc 参数个数。
 * @param argv 参数数组。
 * @return 显式指定返回 true。
 */
bool hasPlatformArgument(int argc, char* argv[])
{
    for (int index = 1; index < argc; ++index)
    {
        const QByteArray argument(argv[index]);
        if (argument == "-platform" || argument == "--platform")
        {
            return true;
        }
    }
    return false;
}
}  // namespace

bool dcompPlatformPluginAvailable()
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0)
    {
        return false;
    }
    const QString exePath = QString::fromWCharArray(buffer, static_cast<int>(length));
    const QFileInfo plugin(QFileInfo(exePath).absolutePath()
                           + QStringLiteral("/platforms/qwindowsdcomp.dll"));
    return plugin.isFile();
}

bool selectDefaultPlatformPlugin(int argc, char* argv[])
{
    if (qEnvironmentVariableIsSet("QT_QPA_PLATFORM") || hasPlatformArgument(argc, argv)
        || !dcompPlatformPluginAvailable())
    {
        return false;
    }
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("windowsdcomp"));
    return true;
}

void clearDefaultPlatformPlugin()
{
    qunsetenv("QT_QPA_PLATFORM");
}
}  // namespace my_dock::win
