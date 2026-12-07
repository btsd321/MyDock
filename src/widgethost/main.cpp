/**
 * @file   main.cpp
 * @brief  小部件宿主进程入口：令牌校验、连接握手、实例管理交给 `HostSession`。
 *
 * @details
 * 进程模型见契约 [docs/widget-host.md] §1：`my_dock_widgets.exe` 由 dock 用 `QProcess`
 * 拉起，全部小部件跑在这一个进程里；它没有自己的配置入口，双击 exe 拿不到令牌时直接退出。
 * 启动顺序：
 * 1. 校验环境变量 `MYDOCK_WIDGET_TOKEN` 存在，否则退出（用户双击 exe 的路径）；
 * 2. `WidgetHostConnection` 读令牌（读后立刻从环境删除）、连管道、发 `host.hello`；
 * 3. 握手成功后才建 `HostSession`（`WidgetStore` + 实例窗口），对应契约的
 *    「连管道 → 握手 → 建实例」；
 * 4. 收到 `host.shutdown`、握手失败或管道断开时落盘并退出。
 *
 * @note
 * - 平台入口用 `QApplication`（小部件窗口是 QWidget）；不要在宿主里 include QtTest。
 * - 与 dock 保持同一套应用名与 DPI 取整策略，`QStandardPaths` 因此算出同一个配置目录。
 * - **本文件不创建 `QNetworkAccessManager`**：天气小部件自己持有它，离线检查
 *   （`scripts/offline-check.ps1`）只放行天气模块。
 */
#include <QApplication>
#include <QByteArray>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QStringList>
#include <QtGlobal>

#include "core/AppInfo.hpp"
#include "widgets/host/HostSession.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetHostConnection.hpp"
#include "widgets/host/WidgetProtocol.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "win/common/PlatformPlugin.hpp"

Q_LOGGING_CATEGORY(lcHostMain, "mydock.widgets.host")

namespace
{
namespace widgets = my_dock::widgets;

/**
 * @brief 列出宿主已注册的内置类型名（写进 `host.hello` 的 `widgetTypes`）。
 * @return 类型名列表；内置注册表为空时返回空列表。
 */
QStringList registeredWidgetTypes()
{
    QStringList types;
    for (const widgets::WidgetType type : widgets::WidgetFactory::instance().types())
    {
        types.append(widgets::widgetTypeName(type));
    }
    return types;
}
}  // namespace

/**
 * @brief 宿主进程入口。
 * @param argc 命令行参数个数。
 * @param argv 命令行参数数组。
 * @return 事件循环退出码；没有令牌时立即返回 0。
 * @note 不接受任何命令行参数：宿主的一切输入都来自环境变量与管道。
 */
int main(int argc, char* argv[])
{
    // 与 dock 用同一套分数缩放取整策略：否则小部件窗口会落在半像素上而发糊
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

    // 发布包只带自编译的 windowsdcomp 平台插件，构造前把平台指到它
    const bool platformSelected = my_dock::win::selectDefaultPlatformPlugin(argc, argv);
    QApplication app(argc, argv);
    if (platformSelected)
    {
        my_dock::win::clearDefaultPlatformPlugin();
    }
    my_dock::core::applyApplicationMetadata();

    const QByteArray tokenName = widgets::tokenEnvironmentVariable().toUtf8();
    if (qEnvironmentVariableIsEmpty(tokenName.constData()))
    {
        // 没有令牌：这是用户双击 exe 的路径，什么都不做（契约 §1）
        qCInfo(lcHostMain) << "no widget token, exiting";
        return 0;
    }

    widgets::WidgetHostConnection::Options options;
    options.hostVersion = my_dock::core::appVersion();
    options.widgetTypes = registeredWidgetTypes();

    qCInfo(lcHostMain) << "registered widget types:" << options.widgetTypes;
    if (options.widgetTypes.isEmpty())
    {
        // 静态注册表为空通常是链接期把 items/*.cpp 当无用目标文件丢了（需 whole-archive）
        qCCritical(lcHostMain) << "no widget types registered; static registration was dropped";
    }
    widgets::WidgetHostConnection connection(options);
    widgets::HostSession session;
    session.attach(&connection);

    // 握手成功后才建实例：契约要求「连管道 → 握手 → 建 widgets.json 里的实例」
    QObject::connect(&connection, &widgets::WidgetHostConnection::ready, &app,
                     [&session]()
                     {
                         session.start();
                     });
    QObject::connect(&connection, &widgets::WidgetHostConnection::exitRequested, &app,
                     [&session](qint32 exitCode, const QString& reason)
                     {
                         session.shutdown();
                         qCInfo(lcHostMain).noquote() << "exiting:" << reason;
                         QCoreApplication::exit(exitCode);
                     });

    QString error;
    if (!connection.start(&error))
    {
        qCInfo(lcHostMain).noquote() << "cannot start widget host:" << error;
        return 0;
    }

    const int exitCode = QApplication::exec();
    // 兜底：正常情况下 exitRequested 里已经落过盘，shutdown() 是幂等的
    session.shutdown();
    return exitCode;
}
