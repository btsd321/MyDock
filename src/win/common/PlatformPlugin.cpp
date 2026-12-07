/**
 * @file   PlatformPlugin.cpp
 * @brief  PlatformPlugin 的实现：Win32 取模块路径 + 设置 / 清除 QT_QPA_PLATFORM。
 */
#include <QByteArray>
#include <QFileInfo>
#include <QString>
#include <array>

// clang-format off
// windows.h 必须最后引入且不能被 clang-format 重排；NOMINMAX 防止它带进 min/max 宏，
// WIN32_LEAN_AND_MEAN 避免拉进不用的子系统头
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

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

/**
 * @brief 当前 exe 旁边的 `platforms/qwindowsdcomp.dll` 是否存在。
 * @return 存在返回 true；取不到 exe 路径或插件缺失返回 false。
 * @note 缓冲区按长路径留余量：`GetModuleFileNameW` 在缓冲不够时返回 nSize 表示路径已被截断、
 *       并不设置错误码；拿截断值拼目录会指向另一个目录，所以这里判为「不可用」而不是继续用。
 *       `4 * MAX_PATH`（1040 个字符）覆盖 `\\?\` 形式的长路径；真超过它说明安装位置已超出
 *       本程序支持的布置，与插件缺失一样按不可用处理。
 */
bool dcompPlatformPluginAvailable()
{
    std::array<wchar_t, 4 * MAX_PATH> buffer{};
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= static_cast<DWORD>(buffer.size()))
    {
        return false;
    }
    const QString exePath = QString::fromWCharArray(buffer.data(), static_cast<int>(length));
    const QFileInfo plugin(QFileInfo(exePath).absolutePath() +
                           QStringLiteral("/platforms/qwindowsdcomp.dll"));
    return plugin.isFile();
}

/**
 * @brief 没有显式指定平台插件时，把平台默认指到自编译的 windowsdcomp。
 * @param argc 命令行参数个数。
 * @param argv 命令行参数数组。
 * @return 已设置环境变量返回 true；外部已指定平台或插件缺失返回 false。
 * @note 环境变量必须在 QApplication 构造前设置，由调用方在构造后清除，子进程不继承。
 */
bool selectDefaultPlatformPlugin(int argc, char* argv[])
{
    if (qEnvironmentVariableIsSet("QT_QPA_PLATFORM") || hasPlatformArgument(argc, argv) ||
        !dcompPlatformPluginAvailable())
    {
        return false;
    }
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("windowsdcomp"));
    return true;
}

/**
 * @brief 清除本模块设置的 QT_QPA_PLATFORM。
 */
void clearDefaultPlatformPlugin()
{
    qunsetenv("QT_QPA_PLATFORM");
}
}  // namespace my_dock::win
