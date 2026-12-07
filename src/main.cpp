/**
 * @file   main.cpp
 * @brief  程序入口：初始化 Qt 应用、单实例保护、日志与 Dock 主窗口。
 *
 * @details
 * 进程内只创建一个 QApplication 与一个 Dock 窗口，采用单主窗口自绘结构，
 * 不含账号、商店、更新等在线组件，保持完全离线。
 *
 * 单实例由 KDSingleApplication（MIT）负责：首个进程成为主实例并监听本地套接字；
 * 再次启动时新进程把「reveal」消息发给主实例后立即退出，主实例唤出 dock，
 * 不会出现第二个 dock 窗口。
 *
 * 主实例在窗口显示之前做三件与注册表有关的启动工作，顺序不能乱：
 * 1. 采纳安装器选项：读 MSI 安装向导留下的一次性 `InstallerAutoStart` 值，写进
 *    `settings.autoStart` 并落盘，然后删值；
 * 2. 自启动对账：配置里开着「开机自启动」就把 HKCU 的 Run 项改写成当前 exe 路径（程序换过
 *    目录后旧路径会失效），关着就清掉遗留项。必须排在第 1 步之后，否则对账会按配置里的旧值
 *    删掉安装器刚写的 Run 值；
 * 3. 恢复桌面图标：上次没正常退出（崩溃或被结束进程）时可能留下「由 dock 隐藏」的标记，
 *    先把图标还回去；事件循环结束时（`aboutToQuit`）再恢复一次，兜住不经 `closeEvent` 的退出。
 *
 * 第 1、2 步失败只记日志（没有界面可提示），配置读不到时整个跳过，避免拿默认值误删用户真实
 * 打开的自启动项。
 *
 * @note 高 DPI 在 Qt 6 默认开启，这里只调整分数缩放的取整策略，
 *       避免 125% / 150% 缩放下出现半像素导致的模糊。
 *
 * @warning 应用级属性必须在窗口创建前设置，否则部分平台会忽略；
 *          KDSingleApplication 必须在 QApplication 之后、窗口之前构造。
 */
#include <kdsingleapplication.h>
#include <windows.h>

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QLoggingCategory>
#include <QString>
#include <QTimer>

#include "core/AppInfo.hpp"
#include "ui/dock/DockWindow.hpp"

Q_LOGGING_CATEGORY(lcApp, "mydock.app")

namespace
{
/// 次实例发给主实例的唤出指令。
QByteArray revealMessage()
{
    return QByteArrayLiteral("reveal");
}

/**
 * @brief 命令行里是否显式指定了 `-platform` / `--platform`。
 * @param argc 参数个数。
 * @param argv 参数数组。
 * @return 显式指定返回 true。
 */
bool appHasPlatformArgument(int argc, char* argv[])
{
    for (int index = 1; index < argc; ++index)
    {
        const QByteArray argument(argv[index]);
        if (argument == "-platform" || argument == "--platform" ||
            argument == "-platformargument" || argument.startsWith("-platform "))
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief 可执行文件旁边是否装了我们自编译的 `windowsdcomp` 平台插件。
 * @return 插件 DLL 存在返回 true。
 * @note 必须在 QApplication 之前调用，所以不能用 QCoreApplication::applicationDirPath()，
 *       此时还没有应用实例；这里直接问 Win32 要模块路径。
 */
bool dcompPluginAvailable()
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0)
    {
        return false;
    }
    const QString exePath = QString::fromWCharArray(buffer, static_cast<int>(length));
    const QFileInfo plugin(QFileInfo(exePath).absolutePath() +
                           QStringLiteral("/platforms/qwindowsdcomp.dll"));
    return plugin.isFile();
}

/**
 * @brief 启动时应用 Alt+I 的桌面图标偏好；桌面视图未就绪时做有限次重试。
 * @param dock 目标 dock 窗口。
 * @param remaining 还能重试几次。
 * @note 登录自启时资源管理器可能尚未把桌面视图准备好，`isVisible()` 会返回 `nullopt`。
 *       只重试失败路径；成功后不再延迟调用（避免把用户刚手动显示的图标又藏起来）。
 */
void applyDesktopIconsPreferenceWithRetry(my_dock::ui::DockWindow& dock, qint32 remaining)
{
    if (dock.applyDesktopIconsPreference(u"startup") || remaining <= 0)
    {
        return;
    }
    QTimer::singleShot(2000, &dock,
                       [&dock, remaining]()
                       {
                           applyDesktopIconsPreferenceWithRetry(dock, remaining - 1);
                       });
}
}  // namespace

/**
 * @brief 应用入口。
 * @param argc 命令行参数个数。
 * @param argv 命令行参数数组。
 * @return Qt 事件循环的退出码；次实例转交唤出请求后返回 0。
 * @note 当前不接受任何命令行参数；后续命令行开关（如 --portable）在此解析。
 */
int main(int argc, char* argv[])
{
    // 允许 125% 等分数缩放按真实比例渲染，而不是取整到 100% / 200%
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

    // 装了 windowsdcomp 平台插件就以它为默认平台：启动台的「真透明」靠它的 DirectComposition
    // 承载，stock windows 插件只有分层窗口（ULW）路径。显式 -platform 或已有的
    // QT_QPA_PLATFORM 优先；插件不在时保持 Qt 默认，行为与旧版本一致。
    // 环境变量只在构造 QApplication 期间设置，随后立即清除，避免子进程继承。
    const bool hasExplicitPlatform =
        qEnvironmentVariableIsSet("QT_QPA_PLATFORM") || appHasPlatformArgument(argc, argv);
    const bool useDcompPlatform = !hasExplicitPlatform && dcompPluginAvailable();
    if (useDcompPlatform)
    {
        qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("windowsdcomp"));
    }
    QApplication app(argc, argv);
    if (useDcompPlatform)
    {
        qunsetenv("QT_QPA_PLATFORM");
    }
    my_dock::core::applyApplicationMetadata();
    // 应用图标编译在资源系统里（assets/icons/app/ 的玻璃砖图标之一）
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/app/app-launcher.png")));

    // 套接字名带用户名与会话：不同用户 / 远程桌面会话各自保留一个 dock，互不抢占
    KDSingleApplication single(my_dock::core::appName(),
                               KDSingleApplication::Option::IncludeUsernameInSocketName |
                                   KDSingleApplication::Option::IncludeSessionInSocketName);
    if (!single.isPrimaryInstance())
    {
        qCInfo(lcApp) << "my_dock already running, forwarding reveal request";
        if (!single.sendMessage(revealMessage()))
        {
            qCWarning(lcApp) << "failed to reach the running instance";
        }
        return 0;
    }

    qCInfo(lcApp) << "starting my_dock" << my_dock::core::appVersion();

    my_dock::ui::DockWindow dock;
    // 安装器选项采纳：MSI 安装向导勾选的「开机自启动」以一次性注册表值交接，必须在下面的
    // 对账之前写进配置，否则对账会按配置里的默认值删掉安装器刚写的 Run 值
    QString installerError;
    if (!dock.adoptInstallerOptions(&installerError))
    {
        qCWarning(lcApp).noquote() << "adopt installer options failed:" << installerError;
    }
    // 自启动对账：配置里开着就确保注册表项指向当前 exe（程序换过目录后旧路径会失效），
    // 配置里关着就清掉遗留项。失败没有界面可提示，只记日志；用户开设置窗口改开关时
    // 才会在对话框里看到具体原因
    QString autoStartError;
    if (!dock.syncAutoStart(&autoStartError))
    {
        qCWarning(lcApp).noquote() << "sync autostart failed:" << autoStartError;
    }
    // 残留的「由 dock 隐藏」标记说明上次没有正常退出（崩溃或被结束进程）：先把桌面图标还回去。
    // 失败只记日志并保留标记，退出时还会再试
    dock.restoreHiddenDesktopIcons(u"startup");
    // 事件循环不经 closeEvent 结束时的兜底；恢复是幂等的，重复触发不会再切换桌面
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &dock,
                     [&dock]()
                     {
                         dock.restoreHiddenDesktopIcons(u"aboutToQuit");
                     });
    QObject::connect(&single, &KDSingleApplication::messageReceived, &dock,
                     [&dock](const QByteArray& message)
                     {
                         if (message == revealMessage())
                         {
                             dock.reveal();
                         }
                         else
                         {
                             qCWarning(lcApp) << "ignored unknown instance message" << message;
                         }
                     });
    dock.show();
    // 上次 Alt+I 选择的是「隐藏」时，登录 / 手动启动后重新隐藏。放在 show() 之后：
    // 上面已先清掉崩溃残留的标记，此时窗口已显示。登录早期桌面视图可能还没就绪，
    // 失败时做两次延迟重试（共 3 次），仍失败只记日志，不打断启动
    applyDesktopIconsPreferenceWithRetry(dock, 2);

    // 诊断钩子（发布版同样生效）：MYDOCK_AUTOTEST_LAUNCHPAD_MS=毫秒 时自动打开启动台，
    // 停留指定时长后退出；只有显式设置该环境变量才会走这里，正常启动不受影响。
    // 解析一次并夹到合理范围；退出定时器在打开之后才挂，保证停留时长从真正打开算起
    {
        constexpr qint32 kAutotestWarmupMs = 3000;
        constexpr qint32 kMaxAutotestHoldMs = 3600 * 1000;
        const qint32 holdMs =
            qMin(qEnvironmentVariableIntValue("MYDOCK_AUTOTEST_LAUNCHPAD_MS"), kMaxAutotestHoldMs);
        if (holdMs > 0)
        {
            qCInfo(lcApp) << "autotest hook active, holding launchpad for" << holdMs << "ms";
            QTimer::singleShot(kAutotestWarmupMs, &dock,
                               [&dock, holdMs]()
                               {
                                   dock.openLaunchPadForDiagnostics();
                                   QTimer::singleShot(holdMs, qApp,
                                                      []()
                                                      {
                                                          QCoreApplication::quit();
                                                      });
                               });
        }
    }
    return QApplication::exec();
}
