/**
 * @file   main.cpp
 * @brief  壁纸辅助进程入口：令牌校验、连接握手，`wallpaper.*` 请求交给 `WallpaperHostSession`。
 *
 * @details
 * 进程边界见 docs/wallpaper-host.md：`my_dock_wallpaper.exe` 由 dock 按需拉起，FFmpeg / Vulkan /
 * glslang 只链接进本进程。启动顺序：
 * 1. 环境变量 `MYDOCK_WALLPAPER_TOKEN` 不存在即退出（用户双击 exe 的路径）；
 * 2. `ipc::ChildConnection` 读令牌（读后立即从环境删除）、连管道、发 `host.hello`，
 *    并监视 dock 进程，dock 结束时本进程也退出；
 * 3. 收到 `host.shutdown`、握手失败或管道断开时关闭来源并退出。
 * 4. `MYDOCK_BACKDROP_WINDOW=1` 时额外起一个独立的背景窗口（D3D11 flip-model swapchain），
 *    用于把视频帧直接呈现到屏幕并统计呈现节奏。
 *
 * @note
 * - 用 `QGuiApplication`：默认不创建窗口（出帧只用 QImage）；只有设置 `MYDOCK_BACKDROP_WINDOW`
 *   时才创建背景窗口。平台插件按产物目录里的 qwindows 加载。
 * - 场景内嵌视频的缓存目录是 `QStandardPaths::CacheLocation` 下的 `wallpaper-video/`。
 */
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QTextStream>
#include <QtGlobal>

#include "core/AppInfo.hpp"
#include "ipc/ChildConnection.hpp"
#include "wallpaper/client/WallpaperIpc.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"
#include "wallpaper/common/types/RenderBackend.hpp"
#include "wallpaperhost/BackdropWindowProbe.hpp"
#include "wallpaperhost/WallpaperHostSession.hpp"
#include "win/common/PlatformPlugin.hpp"

Q_LOGGING_CATEGORY(lcWallpaperHostMain, "mydock.wallpaper.host")

namespace
{
namespace wallpaper = my_dock::wallpaper;

/**
 * @brief 组装子进程连接参数。
 * @return 壁纸协议的方法表、令牌变量、握手业务字段都已填好的参数。
 */
my_dock::ipc::ChildConnection::Options connectionOptions()
{
    QJsonArray backends;
    backends.append(wallpaper::videoBackendKey());
    backends.append(wallpaper::renderBackendKindKey(wallpaper::RenderBackendKind::Vulkan));

    QJsonObject hello;
    hello.insert(QStringLiteral("hostVersion"), my_dock::core::appVersion());
    hello.insert(QStringLiteral("backends"), backends);

    my_dock::ipc::ChildConnection::Options options;
    options.pipeName = wallpaper::wallpaperHostPipeName();
    options.tokenEnvironmentVariable = wallpaper::wallpaperTokenEnvironmentVariable();
    options.codec = wallpaper::wallpaperCodecOptions();
    options.helloMethod = wallpaper::wallpaperHelloMethod();
    options.pingMethod = wallpaper::wallpaperPingMethod();
    options.shutdownMethod = wallpaper::wallpaperShutdownMethod();
    options.inboundMethods = wallpaper::wallpaperDockToHostMethodNames();
    options.outboundMethods = wallpaper::wallpaperHostToDockMethodNames();
    options.helloParams = hello;
    options.watchParentProcess = true;
    return options;
}

/**
 * @brief 内嵌视频缓存目录。
 * @return `<CacheLocation>/wallpaper-video` 绝对路径。
 */
QString videoCacheDir()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation))
        .filePath(QStringLiteral("wallpaper-video"));
}
}  // namespace

/**
 * @brief 辅助进程入口。
 * @param argc 命令行参数个数。
 * @param argv 命令行参数数组（不使用：输入只来自环境变量与管道）。
 * @return 事件循环退出码；没有令牌时立即返回 0。
 */
namespace
{
/**
 * @brief 把 Qt 日志同时写进 `%TEMP%\my_dock-perf\host-<pid>.log`（仅 MYDOCK_HOST_LOG=1 时安装）。
 * @param type 消息级别。
 * @param context 日志上下文（含分类名）。
 * @param message 消息正文。
 * @note 宿主是无控制台进程，stderr 抓不到；诊断窗口呈现路径时需要能落盘的全量日志。
 * @note 日志处理器可能在任意线程被调用（出帧线程也打 qCInfo / qCWarning）：文件句柄与写入用
 *       一把互斥量串行化，否则两个线程会同时写同一个 QFile、日志互相踩行。
 */
void hostLogHandler(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    static QFile* file = []() -> QFile*
    {
        const QString dir = QDir::tempPath() + QStringLiteral("/my_dock-perf");
        QDir().mkpath(dir);
        auto* opened =
            new QFile(dir + QStringLiteral("/host-%1.log").arg(QCoreApplication::applicationPid()));
        if (!opened->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        {
            delete opened;
            return nullptr;
        }
        return opened;
    }();
    if (file == nullptr)
    {
        return;
    }
    static QMutex mutex;
    const QMutexLocker locker(&mutex);
    const char* level = "info";
    switch (type)
    {
        case QtDebugMsg:
            level = "debug";
            break;
        case QtInfoMsg:
            level = "info";
            break;
        case QtWarningMsg:
            level = "warn";
            break;
        case QtCriticalMsg:
        case QtFatalMsg:
            level = "error";
            break;
    }
    QTextStream stream(file);
    stream << QDateTime::currentDateTime().toString(Qt::ISODateWithMs) << " [" << level << "] "
           << (context.category != nullptr ? context.category : "default") << " " << message
           << '\n';
    file->flush();
}

/// @brief 按环境变量决定是否把日志落盘。
void installHostLog()
{
    if (qEnvironmentVariableIntValue("MYDOCK_HOST_LOG") == 1)
    {
        qInstallMessageHandler(hostLogHandler);
    }
}
}  // namespace

int main(int argc, char* argv[])
{
    // 没有令牌就不建 QGuiApplication：用户双击 exe 时不加载平台插件、不留任何痕迹
    const QByteArray tokenName = wallpaper::wallpaperTokenEnvironmentVariable().toUtf8();
    if (qEnvironmentVariableIsEmpty(tokenName.constData()))
    {
        return 0;
    }

    // 发布包只带自编译的 windowsdcomp 平台插件，构造前把平台指到它
    const bool platformSelected = my_dock::win::selectDefaultPlatformPlugin(argc, argv);
    QGuiApplication app(argc, argv);
    if (platformSelected)
    {
        my_dock::win::clearDefaultPlatformPlugin();
    }
    // 三个进程入口共用同一份元数据（配置目录 / 日志分类 / 版本号都从它来）
    my_dock::core::applyApplicationMetadata();
    // 本进程没有窗口：不因「最后一个窗口关闭」退出，只由连接决定生命周期
    QGuiApplication::setQuitOnLastWindowClosed(false);

    my_dock::ipc::ChildConnection connection(connectionOptions());
    my_dock::wallpaperhost::WallpaperHostSession session(videoCacheDir());
    session.attach(&connection);

    QObject::connect(&connection, &my_dock::ipc::ChildConnection::exitRequested, &app,
                     [&session](qint32 exitCode, const QString& reason)
                     {
                         session.shutdown();
                         qCInfo(lcWallpaperHostMain).noquote() << "exiting:" << reason;
                         QCoreApplication::exit(exitCode);
                     });

    QString error;
    if (!connection.start(&error))
    {
        qCInfo(lcWallpaperHostMain).noquote() << "cannot start wallpaper host:" << error;
        return 0;
    }

    installHostLog();

    // MYDOCK_BACKDROP_WINDOW=1 时起一个独立的 GPU 背景窗口（呈现视频帧并统计呈现节奏）
    my_dock::wallpaperhost::startBackdropWindowProbe();

    const int exitCode = QGuiApplication::exec();
    my_dock::wallpaperhost::stopBackdropWindowProbe();
    // 兜底：正常情况下 exitRequested 里已经关过来源，shutdown() 是幂等的
    session.shutdown();
    return exitCode;
}
