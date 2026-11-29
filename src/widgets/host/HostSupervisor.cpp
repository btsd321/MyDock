/**
 * @file   HostSupervisor.cpp
 * @brief  dock 侧小部件宿主监督者的实现：进程监督、状态机、退避重启与命令转发。
 *
 * @details
 * 本文件只管「进程与策略」：协议细节（分帧、握手、请求表、心跳）在 `HostProtocolChannel`，
 * 实例语义在宿主的 `HostSession`，退避与崩溃预算在 `HostRestartPolicy`。三条主线：
 * - **进程**：`launchAttempt()` → `QProcess::start()` → `onProcessFinished()` 统一收尾
 *   （正常关闭 / 手动重启 / 崩溃重启三条分支）；
 * - **连接**：`QLocalServer` 收到连接就交给协议通道，通道的六类信号各接一个私有槽；
 * - **策略**：失败一次只记一次崩溃、只排一次重启。
 *
 * @note 除析构里对已被 `kill()` 的子进程做一次有上限的 `waitForFinished()` 外没有阻塞点。
 *
 * @warning 不要在 `hostStateChanged` 的槽里同步调 `shutdownHost()`：那会在进程退出的
 *          信号处理中再次改写状态机。
 */
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QTimer>
#include <QtGlobal>

#include "widgets/host/HostConnection.hpp"
#include "widgets/host/HostProtocolChannel.hpp"
#include "widgets/host/HostSupervisor.hpp"

namespace my_dock::widgets
{
// 头文件用 Q_DECLARE_LOGGING_CATEGORY 声明它，因此必须定义在同一个命名空间里
Q_LOGGING_CATEGORY(lcHostSupervisor, "mydock.widgets.host")

namespace
{
/// 析构时等待已被 `kill()` 的子进程退出的上限（毫秒）。
constexpr qint32 kKillWaitMs = 3000;

/**
 * @brief 生成 128 位随机令牌。
 * @return 32 个十六进制字符。
 * @note 用系统 CSPRNG：令牌要挡住同用户的其他进程冒充宿主（契约 §2）。
 */
QString generateToken()
{
    QString token;
    token.reserve(kHostTokenBytes * 2);
    for (qint32 index = 0; index < kHostTokenBytes / 4; ++index)
    {
        token += QStringLiteral("%1").arg(QRandomGenerator::system()->generate(), 8, 16,
                                          QLatin1Char('0'));
    }
    return token;
}
}  // namespace

HostSupervisor::HostSupervisor(QObject* parent) : QObject(parent)
{
    initialize();
}

#ifdef MYDOCK_TESTING
HostSupervisor::HostSupervisor(const Options& options, QObject* parent)
    : QObject(parent), m_options(options)
{
    initialize();
}
#endif

HostSupervisor::~HostSupervisor()
{
    // 不允许留孤儿进程：先停全部定时器与连接（避免重入重启），再强制结束子进程
    for (QTimer* timer : {m_handshakeTimer, m_backoffTimer, m_shutdownTimer})
    {
        timer->stop();
    }
    m_channel->detach();
    if (m_process->state() != QProcess::NotRunning)
    {
        qCInfo(lcHostSupervisor) << "terminating widget host on supervisor destruction";
        m_process->kill();
        if (!m_process->waitForFinished(kKillWaitMs))
        {
            qCWarning(lcHostSupervisor) << "widget host did not exit within" << kKillWaitMs << "ms";
        }
    }
    if (m_server->isListening())
    {
        m_server->close();
    }
}

void HostSupervisor::initialize()
{
    m_pipeName = m_options.pipeName.isEmpty() ? widgetHostPipeName() : m_options.pipeName;
    m_policy.configure(m_options.backoffBaseMs, m_options.backoffMaxMs,
                       m_options.crashBudgetWindowMs, m_options.crashBudgetCount);

    // 服务端：只允许当前用户连接（契约 §2）
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    connect(m_server, &QLocalServer::newConnection, this, &HostSupervisor::onNewConnection);

    // 协议通道：分帧、握手、请求表与心跳都在它里面
    HostProtocolChannel::Options channelOptions;
    channelOptions.requestTimeoutMs = m_options.requestTimeoutMs;
    channelOptions.pingIntervalMs = m_options.pingIntervalMs;
    channelOptions.pingTimeoutMs = m_options.pingTimeoutMs;
    channelOptions.maxPingTimeouts = m_options.maxPingTimeouts;
    m_channel = new HostProtocolChannel(channelOptions, this);
    connect(m_channel, &HostProtocolChannel::handshakeSucceeded, this,
            &HostSupervisor::onHandshakeSucceeded);
    connect(m_channel, &HostProtocolChannel::protocolViolation, this,
            &HostSupervisor::failProtocol);
    connect(m_channel, &HostProtocolChannel::requestFailed, this,
            &HostSupervisor::onChannelRequestFailed);
    connect(m_channel, &HostProtocolChannel::responseReceived, this,
            &HostSupervisor::onChannelResponse);
    connect(m_channel, &HostProtocolChannel::eventReceived, this, &HostSupervisor::onChannelEvent);
    connect(m_channel, &HostProtocolChannel::heartbeatLost, this,
            [this](qint32 consecutive)
            {
                emit hostError(QStringLiteral("小部件宿主无响应，正在重启"));
                failProtocol(QStringLiteral("宿主连续 %1 次心跳超时").arg(consecutive));
            });
    connect(m_channel, &HostProtocolChannel::disconnected, this,
            [this]()
            {
                // 连接断开时把在途请求标记为失败：detach() 会直接清空待响应表，
                // 不先上报的话 dock 侧的命令会静默消失、菜单一直停在等待态
                m_channel->failAllPending(QStringLiteral("小部件宿主连接断开"));
                m_channel->detach();
                // 正常关闭时由 shutdown 定时器兜底；其余情况立刻结束进程，让退出逻辑排重启
                if (!m_shuttingDown && m_process->state() != QProcess::NotRunning)
                {
                    qCWarning(lcHostSupervisor) << "widget host closed the pipe, terminating it";
                    stopHostProcess();
                }
            });

    // 进程：stdout / stderr 分开读，按行转发到 mydock.widgets.host
    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this,
            [this]()
            {
                logProcessOutput(m_process->readAllStandardOutput(), false);
            });
    connect(m_process, &QProcess::readyReadStandardError, this,
            [this]()
            {
                logProcessOutput(m_process->readAllStandardError(), true);
            });
    connect(m_process, QOverload<qint32, QProcess::ExitStatus>::of(&QProcess::finished), this,
            &HostSupervisor::onProcessFinished);
    connect(m_process, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error)
            {
                // FailedToStart 没有 finished 信号：自己按一次崩溃处理，否则会卡在 Starting
                if (error != QProcess::FailedToStart || m_shuttingDown)
                {
                    return;
                }
                qCWarning(lcHostSupervisor) << "widget host failed to start:" << m_process->error();
                onHostFailure(QStringLiteral("小部件宿主启动失败"));
            });

    m_handshakeTimer = new QTimer(this);
    m_handshakeTimer->setSingleShot(true);
    connect(m_handshakeTimer, &QTimer::timeout, this,
            [this]()
            {
                failProtocol(
                    QStringLiteral("宿主 %1 ms 内没有完成握手").arg(m_options.handshakeTimeoutMs));
            });

    m_backoffTimer = new QTimer(this);
    m_backoffTimer->setSingleShot(true);
    connect(m_backoffTimer, &QTimer::timeout, this, &HostSupervisor::launchAttempt);

    m_shutdownTimer = new QTimer(this);
    m_shutdownTimer->setSingleShot(true);
    connect(m_shutdownTimer, &QTimer::timeout, this,
            [this]()
            {
                qCWarning(lcHostSupervisor) << "widget host ignored host.shutdown, killing it";
                stopHostProcess();
            });
}

// ---- 生命周期 ----

void HostSupervisor::start()
{
    if (m_state == HostState::GaveUp)
    {
        qCInfo(lcHostSupervisor) << "widget host gave up earlier, use restartHost()";
        return;
    }
    if (m_state != HostState::Stopped)
    {
        return;
    }
    launchAttempt();
}

void HostSupervisor::launchAttempt()
{
    if (m_process->state() != QProcess::NotRunning)
    {
        return;
    }
    m_restartPending = false;
    m_shuttingDown = false;

    QString listenError;
    if (!ensureListening(&listenError))
    {
        emit hostError(QStringLiteral("无法监听小部件管道：%1").arg(listenError));
        setState(HostState::GaveUp);
        return;
    }
    if (!launchHost())
    {
        setState(HostState::GaveUp);
        return;
    }
    setState(HostState::Starting);
    m_handshakeTimer->start(m_options.handshakeTimeoutMs);
}

void HostSupervisor::shutdownHost()
{
    m_backoffTimer->stop();
    m_restartPending = false;
    if (m_process->state() == QProcess::NotRunning && !m_channel->hasConnection())
    {
        setState(HostState::Stopped);
        return;
    }

    m_shuttingDown = true;
    if (m_channel->isReady())
    {
        // 带超时：宿主可能卡在落盘里，响应也要有兜底
        m_channel->sendRequest(WidgetMethod::HostShutdown, QJsonObject(), true, nullptr);
    }
    if (m_process->state() != QProcess::NotRunning)
    {
        m_shutdownTimer->start(m_options.shutdownTimeoutMs);
    }
    else
    {
        setState(HostState::Stopped);
    }
}

void HostSupervisor::restartHost()
{
    m_policy.reset();
    m_restartPending = true;
    m_shuttingDown = false;
    m_backoffTimer->stop();
    if (m_process->state() == QProcess::NotRunning)
    {
        launchAttempt();
        return;
    }
    // 进程还在：先结束它，由 onProcessFinished() 的「手动重启」分支重新拉起
    qCInfo(lcHostSupervisor) << "restarting widget host on request";
    m_handshakeTimer->stop();
    m_channel->failAllPending(QStringLiteral("小部件宿主正在重启"));
    m_channel->detach();
    stopHostProcess();
}

HostSupervisor::HostState HostSupervisor::state() const
{
    return m_state;
}

bool HostSupervisor::isHostRunning() const
{
    return m_process->state() != QProcess::NotRunning;
}

qint64 HostSupervisor::hostProcessId() const
{
    return (m_process->state() == QProcess::Running) ? m_process->processId() : 0;
}

QString HostSupervisor::pipeName() const
{
    return m_pipeName;
}

QStringList HostSupervisor::hostWidgetTypes() const
{
    return m_hostWidgetTypes;
}

QList<WidgetInstance> HostSupervisor::instances() const
{
    return m_instances;
}

// ---- 命令入口 ----

void HostSupervisor::widgetAdd(WidgetType type)
{
    QJsonObject params;
    params.insert(QStringLiteral("type"), widgetTypeName(type));
    m_channel->sendRequest(WidgetMethod::WidgetAdd, params, true, nullptr);
}

void HostSupervisor::widgetRemove(const QString& instanceId)
{
    QJsonObject params;
    params.insert(QStringLiteral("instanceId"), instanceId);
    m_channel->sendRequest(WidgetMethod::WidgetRemove, params, true, nullptr);
}

void HostSupervisor::widgetSetVisible(const QString& instanceId, bool visible)
{
    QJsonObject params;
    params.insert(QStringLiteral("instanceId"), instanceId);
    params.insert(QStringLiteral("visible"), visible);
    m_channel->sendRequest(WidgetMethod::WidgetSetVisible, params, true, nullptr);
}

void HostSupervisor::setAllVisible(bool visible)
{
    widgetSetVisible(QStringLiteral("*"), visible);
}

void HostSupervisor::widgetConfigure(const QString& instanceId, const QJsonObject& settings)
{
    QJsonObject params;
    params.insert(QStringLiteral("instanceId"), instanceId);
    params.insert(QStringLiteral("settings"), settings);
    m_channel->sendRequest(WidgetMethod::WidgetConfigure, params, true, nullptr);
}

void HostSupervisor::widgetList()
{
    m_channel->sendRequest(WidgetMethod::WidgetList, QJsonObject(), true, nullptr);
}

void HostSupervisor::setSkin(const QString& skinId, qint32 cornerRadius, qint32 opacity)
{
    QJsonObject params;
    params.insert(QStringLiteral("id"), skinId);
    // 负数表示「沿用皮肤自己的值」，由宿主判定，这里原样转发
    params.insert(QStringLiteral("cornerRadius"), cornerRadius);
    params.insert(QStringLiteral("opacity"), opacity);
    m_channel->sendRequest(WidgetMethod::HostSetSkin, params, true, nullptr);
}

void HostSupervisor::setState(HostState state)
{
    if (m_state == state)
    {
        return;
    }
    m_state = state;
    qCInfo(lcHostSupervisor) << "state ->" << hostStateName(state);
    emit hostStateChanged(state);
}

bool HostSupervisor::ensureListening(QString* error)
{
    if (m_server->isListening())
    {
        return true;
    }
    // 上次崩溃可能留下同名管道：先删再 listen（与单实例的做法一致）
    QLocalServer::removeServer(m_pipeName);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server->listen(m_pipeName))
    {
        if (error != nullptr)
        {
            *error = m_server->errorString();
        }
        return false;
    }
    qCInfo(lcHostSupervisor) << "listening on widget pipe" << m_pipeName;
    return true;
}

bool HostSupervisor::launchHost()
{
    const QString executable = m_options.hostExecutablePath.isEmpty()
                                   ? defaultHostExecutablePath()
                                   : m_options.hostExecutablePath;
    if (!QFileInfo::exists(executable))
    {
        // 装错目录时不要反复重试：直接放弃并把原因交给 UI
        const QString message =
            QStringLiteral("找不到小部件宿主程序：%1").arg(QDir::toNativeSeparators(executable));
        qCCritical(lcHostSupervisor).noquote() << message;
        emit hostError(message);
        return false;
    }

    m_token = generateToken();
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(tokenEnvironmentVariable(), m_token);
    m_process->setProcessEnvironment(environment);
    m_process->setProgram(executable);
    m_process->setArguments(QStringList());
    m_process->start();
    qCInfo(lcHostSupervisor) << "starting widget host" << executable << "pid"
                             << m_process->processId();
    return true;
}

void HostSupervisor::onHostFailure(const QString& reason)
{
    // 统一收尾：记一次崩溃，预算内退避重启，超预算停止
    m_policy.recordCrash(QDateTime::currentMSecsSinceEpoch());
    if (m_policy.budgetExhausted())
    {
        qCWarning(lcHostSupervisor) << "widget host failed" << m_policy.crashCount()
                                    << "times in the budget window, giving up";
        emit hostError(QStringLiteral("%1，已停止重启").arg(reason));
        setState(HostState::GaveUp);
        return;
    }
    const qint32 delay = m_policy.nextBackoffMs();
    qCWarning(lcHostSupervisor) << "restarting widget host in" << delay << "ms";
    setState(HostState::Restarting);
    m_backoffTimer->start(delay);
}

void HostSupervisor::stopHostProcess()
{
    if (m_process->state() == QProcess::NotRunning)
    {
        return;
    }
    qCInfo(lcHostSupervisor) << "killing widget host pid" << m_process->processId();
    m_process->kill();
}

void HostSupervisor::onProcessFinished(qint32 exitCode, QProcess::ExitStatus exitStatus)
{
    const bool normalClose = m_shuttingDown;
    const bool manualRestart = m_restartPending;
    m_shuttingDown = false;
    m_restartPending = false;
    m_shutdownTimer->stop();

    qCInfo(lcHostSupervisor) << "widget host exited, code" << exitCode << "status"
                             << static_cast<qint32>(exitStatus);
    teardownConnection();
    m_channel->failAllPending(normalClose ? QStringLiteral("小部件宿主已关闭")
                                          : QStringLiteral("小部件宿主已退出"));

    if (normalClose)
    {
        setState(HostState::Stopped);
        return;
    }
    if (manualRestart)
    {
        launchAttempt();
        return;
    }
    onHostFailure(QStringLiteral("小部件宿主反复崩溃"));
}

// ---- 连接与协议回调 ----

void HostSupervisor::onNewConnection()
{
    while (m_server->hasPendingConnections())
    {
        QLocalSocket* socket = m_server->nextPendingConnection();
        if (socket == nullptr)
        {
            continue;
        }
        if (m_channel->hasConnection())
        {
            // 同一时刻只允许一个宿主：后来的连接直接拒绝，防止其他进程抢占
            qCWarning(lcHostSupervisor) << "rejecting an extra widget host connection";
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        qCInfo(lcHostSupervisor) << "widget host connected, waiting for host.hello";
        m_channel->attach(socket, m_token);
    }
}

void HostSupervisor::failProtocol(const QString& reason)
{
    qCWarning(lcHostSupervisor).noquote() << "widget host failure:" << reason;
    m_handshakeTimer->stop();
    m_channel->failAllPending(reason);
    m_channel->detach();
    stopHostProcess();
}

void HostSupervisor::teardownConnection()
{
    m_handshakeTimer->stop();
    m_channel->detach();
}

void HostSupervisor::onHandshakeSucceeded(qint32 hostPid, const QStringList& widgetTypes)
{
    m_handshakeTimer->stop();
    m_hostWidgetTypes = widgetTypes;
    setState(HostState::Ready);
    m_channel->startHeartbeat();
    emit hostReady(hostPid, m_hostWidgetTypes);
}

void HostSupervisor::onChannelRequestFailed(WidgetMethod method, const QString& errorCode,
                                            const QString& message)
{
    emit commandFailed(methodName(method), errorCode, message);
}

void HostSupervisor::onChannelResponse(WidgetMethod method, const QJsonObject& requestParams,
                                       const QJsonValue& result)
{
    switch (method)
    {
        case WidgetMethod::WidgetList:
            m_instances = instancesFromParams(result.toObject());
            emit instancesChanged(m_instances);
            break;
        case WidgetMethod::WidgetAdd:
        {
            WidgetType type = WidgetType::Clock;
            parseWidgetType(requestParams.value(QStringLiteral("type")).toString(), &type);
            const QString instanceId =
                result.toObject().value(QStringLiteral("instanceId")).toString();
            emit widgetAdded(type, instanceId);
            break;
        }
        case WidgetMethod::WidgetConfigure:
            emit widgetConfigured(requestParams.value(QStringLiteral("instanceId")).toString(),
                                  result.toObject().value(QStringLiteral("settings")).toObject());
            break;
        default:
            // 其余命令没有需要回传给 UI 的结果
            break;
    }
}

void HostSupervisor::onChannelEvent(WidgetMethod method, const QJsonObject& params)
{
    switch (method)
    {
        case WidgetMethod::WidgetChanged:
            m_instances = instancesFromParams(params);
            emit instancesChanged(m_instances);
            break;
        case WidgetMethod::WidgetQuarantined:
            emit instanceQuarantined(params.value(QStringLiteral("instanceId")).toString(),
                                     params.value(QStringLiteral("reason")).toString());
            break;
        case WidgetMethod::HostError:
            emit hostError(params.value(QStringLiteral("message")).toString());
            break;
        default:
            qCWarning(lcHostSupervisor) << "ignoring unexpected event:" << methodName(method);
            break;
    }
}

void HostSupervisor::logProcessOutput(const QByteArray& data, bool stdErr)
{
    const QStringList lines =
        QString::fromLocal8Bit(data).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines)
    {
        if (stdErr)
        {
            qCWarning(lcHostSupervisor).noquote() << "host[err]:" << line.trimmed();
        }
        else
        {
            qCInfo(lcHostSupervisor).noquote() << "host:" << line.trimmed();
        }
    }
}

}  // namespace my_dock::widgets
