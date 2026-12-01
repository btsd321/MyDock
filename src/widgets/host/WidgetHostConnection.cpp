/**
 * @file   WidgetHostConnection.cpp
 * @brief  宿主侧小部件连接的实现：参数映射与方法 / 错误码转换。
 *
 * @details
 * 协议本身全部在 `ipc::ChildConnection`：本文件把小部件方法表、握手参数与错误码表
 * 交给它，并把按名字分发的请求转成 `WidgetMethod` 交给 `HostRequestHandler`。
 *
 * @warning 本文件不认识 `WidgetStore`：`widget.*` 的语义经 `HostRequestHandler` 注入。
 */
#include <QJsonArray>
#include <QLoggingCategory>
#include <utility>

#include "ipc/ChildConnection.hpp"
#include "ipc/SessionPipeName.hpp"
#include "widgets/host/WidgetHostConnection.hpp"

Q_LOGGING_CATEGORY(lcWidgetHostConnection, "mydock.widgets.host")

namespace my_dock::widgets
{
namespace
{
/**
 * @brief 把小部件连接参数换成通用子进程连接参数。
 * @param options 小部件连接参数。
 * @return 通用连接参数：方法表、令牌变量、握手业务字段都已填好。
 */
ipc::ChildConnection::Options childOptions(const WidgetHostConnection::Options& options)
{
    QJsonArray types;
    for (const QString& typeName : options.widgetTypes)
    {
        types.append(typeName);
    }
    QJsonObject hello;
    hello.insert(QStringLiteral("hostVersion"), options.hostVersion);
    hello.insert(QStringLiteral("widgetTypes"), types);

    ipc::ChildConnection::Options result;
    result.pipeName = options.pipeName.isEmpty() ? widgetHostPipeName() : options.pipeName;
    result.token = options.token;
    result.tokenEnvironmentVariable = tokenEnvironmentVariable();
    result.codec = widgetCodecOptions();
    result.helloMethod = methodName(WidgetMethod::HostHello);
    result.pingMethod = methodName(WidgetMethod::HostPing);
    result.shutdownMethod = methodName(WidgetMethod::HostShutdown);
    result.inboundMethods = dockToHostMethodNames();
    result.outboundMethods = hostToDockMethodNames();
    result.helloParams = hello;
    result.handshakeTimeoutMs = options.handshakeTimeoutMs;
    result.parentProcessId = options.dockProcessId;
    result.watchParentProcess = options.watchDockProcess;
    return result;
}
}  // namespace

QString widgetHostPipeName()
{
    return ipc::sessionScopedPipeName(widgetHostPipePrefix());
}

HostReply HostReply::success(const QJsonValue& value)
{
    HostReply reply;
    reply.ok = true;
    reply.result = value;
    return reply;
}

HostReply HostReply::failure(ErrorCode errorCode, const QString& errorMessage)
{
    HostReply reply;
    reply.ok = false;
    reply.code = errorCode;
    reply.message = errorMessage;
    return reply;
}

WidgetHostConnection::WidgetHostConnection(QObject* parent)
    : WidgetHostConnection(Options{}, parent)
{
}

WidgetHostConnection::WidgetHostConnection(const Options& options, QObject* parent)
    : QObject(parent), m_options(options)
{
    m_child = new ipc::ChildConnection(childOptions(m_options), this);
    connect(m_child, &ipc::ChildConnection::ready, this, &WidgetHostConnection::ready);
    connect(m_child, &ipc::ChildConnection::exitRequested, this,
            &WidgetHostConnection::exitRequested);
    m_child->setRequestHandler(
        [this](const QString& name, const QJsonObject& params)
        {
            ipc::Reply reply;
            WidgetMethod method = WidgetMethod::HostPing;
            if (!m_requestHandler)
            {
                // 通用连接只把 dock → 宿主的方法交过来；走到这里说明没有注册处理器
                reply.code = errorCodeName(ErrorCode::UnknownMethod);
                reply.message = QStringLiteral("宿主没有注册请求处理器");
                return reply;
            }
            if (!parseMethod(name, &method))
            {
                // 连接层已按方法表过滤，正常走不到；两侧方法表不一致时留痕，别报成「没有处理器」
                qCWarning(lcWidgetHostConnection) << "unparsable widget method:" << name;
                reply.code = errorCodeName(ErrorCode::UnknownMethod);
                reply.message = QStringLiteral("不认识的方法：%1").arg(name);
                return reply;
            }
            const HostReply hostReply = m_requestHandler(method, params);
            reply.ok = hostReply.ok;
            reply.result = hostReply.result;
            reply.code = errorCodeName(hostReply.code);
            reply.message = hostReply.message;
            return reply;
        });
}

WidgetHostConnection::~WidgetHostConnection() = default;

void WidgetHostConnection::setRequestHandler(HostRequestHandler handler)
{
    m_requestHandler = std::move(handler);
}

void WidgetHostConnection::setShutdownHandler(std::function<void()> handler)
{
    m_child->setShutdownHandler(std::move(handler));
}

QString WidgetHostConnection::hostVersion() const
{
    return m_options.hostVersion;
}

bool WidgetHostConnection::start(QString* error)
{
    return m_child->start(error);
}

bool WidgetHostConnection::isReady() const
{
    return m_child->isReady();
}

QString WidgetHostConnection::pipeName() const
{
    return m_child->pipeName();
}

bool WidgetHostConnection::sendEvent(WidgetMethod method, const QJsonObject& params)
{
    if (isDockToHost(method))
    {
        // 方向写错是代码缺陷：事件只能是宿主 → dock 的方法
        qCWarning(lcWidgetHostConnection)
            << "refusing to send dock-to-host method as event:" << methodName(method);
        return false;
    }
    return m_child->sendEvent(methodName(method), params);
}
}  // namespace my_dock::widgets
