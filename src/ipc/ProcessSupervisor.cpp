/**
 * @file   ProcessSupervisor.cpp
 * @brief  通用子进程监督者的实现：进程监督、状态机、退避重启与正常关闭。
 *
 * @details
 * 本文件只管「进程与策略」：协议细节（分帧、握手、请求表、心跳）在 `ProtocolChannel`，
 * 退避与崩溃预算在 `RestartPolicy`。三条主线：
 * - **进程**：`launchAttempt()` → `QProcess::start()` → `onProcessFinished()` 统一收尾
 *   （正常关闭 / 崩溃重启两条分支）；
 * - **连接**：`QLocalServer` 收到连接就交给协议通道，通道的信号各接一个私有槽或原样转发；
 * - **策略**：失败一次只记一次崩溃、只排一次重启。
 *
 * @note 除析构里对已被 `kill()` 的子进程做一次有上限的 `waitForFinished()` 外没有阻塞点。
 *
 * @warning 不要在 `stateChanged` 的槽里同步调 `shutdown()`：那会在进程退出的信号处理中
 *          再次改写状态机。
 */
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QStringList>
#include <QTimer>
#include <QtGlobal>

#include "core/PathText.hpp"
#include "ipc/ProcessSupervisor.hpp"

Q_LOGGING_CATEGORY(lcIpcSupervisor, "mydock.ipc.supervisor")

namespace my_dock::ipc
{
namespace
{
/// 析构时等待已被 `kill()` 的子进程退出的上限（毫秒）。
constexpr qint32 kKillWaitMs = 3000;
}  // namespace

ProcessSupervisor::ProcessSupervisor(const Options& options, QObject* parent)
    : QObject(parent), m_options(options)
{
    m_policy.configure(m_options.backoffBaseMs, m_options.backoffMaxMs,
                       m_options.crashBudgetWindowMs, m_options.crashBudgetCount);

    // 服务端：只允许当前用户连接
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    connect(m_server, &QLocalServer::newConnection, this, &ProcessSupervisor::onNewConnection);

    // 协议通道：分帧、握手、请求表与心跳都在它里面
    m_channel = new ProtocolChannel(m_options.channel, this);
    connect(m_channel, &ProtocolChannel::handshakeSucceeded, this,
            &ProcessSupervisor::onHandshakeSucceeded);
    connect(m_channel, &ProtocolChannel::protocolViolation, this, &ProcessSupervisor::failProtocol);
    connect(m_channel, &ProtocolChannel::requestFailed, this, &ProcessSupervisor::requestFailed);
    connect(m_channel, &ProtocolChannel::responseReceived, this,
            &ProcessSupervisor::responseReceived);
    connect(m_channel, &ProtocolChannel::eventReceived, this, &ProcessSupervisor::eventReceived);
    connect(m_channel, &ProtocolChannel::heartbeatLost, this,
            [this](qint32 consecutive)
            {
                emit processError(m_options.texts.heartbeatLost);
                failProtocol(m_options.texts.heartbeatTimeouts.arg(consecutive));
            });
    connect(m_channel, &ProtocolChannel::disconnected, this,
            &ProcessSupervisor::onChannelDisconnected);

    // 进程：stdout / stderr 分开读，按行转发到日志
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
            &ProcessSupervisor::onProcessFinished);
    connect(m_process, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error)
            {
                // FailedToStart 没有 finished 信号：自己按一次崩溃处理，否则会卡在 Starting
                if (error != QProcess::FailedToStart || m_shuttingDown)
                {
                    return;
                }
                qCWarning(lcIpcSupervisor)
                    << "child process failed to start:" << m_process->error();
                onFailure(m_options.texts.startFailed);
            });

    m_handshakeTimer = new QTimer(this);
    m_handshakeTimer->setSingleShot(true);
    connect(m_handshakeTimer, &QTimer::timeout, this,
            [this]()
            {
                failProtocol(m_options.texts.handshakeTimeout.arg(m_options.handshakeTimeoutMs));
            });

    m_backoffTimer = new QTimer(this);
    m_backoffTimer->setSingleShot(true);
    connect(m_backoffTimer, &QTimer::timeout, this, &ProcessSupervisor::launchAttempt);

    m_shutdownTimer = new QTimer(this);
    m_shutdownTimer->setSingleShot(true);
    connect(m_shutdownTimer, &QTimer::timeout, this,
            [this]()
            {
                qCWarning(lcIpcSupervisor)
                    << "child process ignored" << m_options.channel.shutdownMethod << "killing it";
                stopProcess();
            });
}

ProcessSupervisor::~ProcessSupervisor()
{
    // 不允许留孤儿进程：先停全部定时器与连接（避免重入重启），再强制结束子进程
    for (QTimer* timer : {m_handshakeTimer, m_backoffTimer, m_shutdownTimer})
    {
        timer->stop();
    }
    m_channel->detach();
    // 析构里不能再进状态机：先摘掉 m_process 的全部信号，否则 waitForFinished() 可能
    // 同步投递 finished，重入 onProcessFinished() 后 emit 信号、访问半销毁的成员
    m_process->disconnect(this);
    if (m_process->state() != QProcess::NotRunning)
    {
        qCInfo(lcIpcSupervisor) << "terminating child process on supervisor destruction";
        m_process->kill();
        if (!m_process->waitForFinished(kKillWaitMs))
        {
            qCWarning(lcIpcSupervisor)
                << "child process did not exit within" << kKillWaitMs << "ms";
        }
    }
    if (m_server->isListening())
    {
        m_server->close();
    }
}

QString ProcessSupervisor::siblingExecutablePath(QStringView baseName)
{
    QString name = baseName.toString();
#ifdef Q_OS_WIN
    name += QStringLiteral(".exe");
#endif
    return QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(name);
}

// ---- 生命周期 ----

void ProcessSupervisor::start()
{
    if (m_state == State::GaveUp)
    {
        qCInfo(lcIpcSupervisor)
            << "child process gave up earlier, recreate the supervisor to retry";
        return;
    }
    if (m_state != State::Stopped)
    {
        return;
    }
    launchAttempt();
}

void ProcessSupervisor::launchAttempt()
{
    if (m_process->state() != QProcess::NotRunning)
    {
        return;
    }
    m_shuttingDown = false;

    QString listenError;
    if (!ensureListening(&listenError))
    {
        emit processError(m_options.texts.listenFailed.arg(listenError));
        setState(State::GaveUp);
        return;
    }
    if (!launchProcess())
    {
        setState(State::GaveUp);
        return;
    }
    // QProcess::start() 可能同步失败：errorOccurred(FailedToStart) 已经走过 onFailure()
    // 的统一收尾（Restarting 或 GaveUp），此时进程不在运行，不能再把状态覆盖成 Starting
    if (m_process->state() == QProcess::NotRunning)
    {
        return;
    }
    setState(State::Starting);
    m_handshakeClock.start();
    m_handshakeTimer->start(m_options.handshakeTimeoutMs);
}

void ProcessSupervisor::shutdown()
{
    m_backoffTimer->stop();
    if (m_process->state() == QProcess::NotRunning && !m_channel->hasConnection())
    {
        setState(State::Stopped);
        return;
    }

    m_shuttingDown = true;
    if (m_channel->isReady())
    {
        // 带超时：子进程可能卡在落盘里，响应也要有兜底
        m_channel->sendRequest(m_options.channel.shutdownMethod, QJsonObject(), true, nullptr);
    }
    if (m_process->state() != QProcess::NotRunning)
    {
        m_shutdownTimer->start(m_options.shutdownTimeoutMs);
    }
    else
    {
        setState(State::Stopped);
    }
}

void ProcessSupervisor::sendRequest(const QString& method, const QJsonObject& params)
{
    m_channel->sendRequest(method, params, true, nullptr);
}

ProcessSupervisor::State ProcessSupervisor::state() const
{
    return m_state;
}

bool ProcessSupervisor::isRunning() const
{
    return m_process->state() != QProcess::NotRunning;
}

qint64 ProcessSupervisor::processId() const
{
    return (m_process->state() == QProcess::Running) ? m_process->processId() : 0;
}

QString ProcessSupervisor::pipeName() const
{
    return m_options.pipeName;
}

QJsonObject ProcessSupervisor::helloParams() const
{
    return m_helloParams;
}

void ProcessSupervisor::setState(State state)
{
    if (m_state == state)
    {
        return;
    }
    m_state = state;
    qCInfo(lcIpcSupervisor) << "state ->" << processStateName(state);
    emit stateChanged(state);
}

bool ProcessSupervisor::ensureListening(QString* error)
{
    if (m_server->isListening())
    {
        return true;
    }
    // 上次崩溃可能留下同名管道：先删再 listen（与单实例的做法一致）
    QLocalServer::removeServer(m_options.pipeName);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server->listen(m_options.pipeName))
    {
        if (error != nullptr)
        {
            *error = m_server->errorString();
        }
        return false;
    }
    qCInfo(lcIpcSupervisor) << "listening on pipe" << m_options.pipeName;
    return true;
}

QString ProcessSupervisor::generateToken() const
{
    // 用系统 CSPRNG：令牌要挡住同用户的其他进程冒充子进程
    const qint32 words = qMax(1, m_options.tokenBytes / 4);
    QString token;
    token.reserve(words * 8);
    for (qint32 index = 0; index < words; ++index)
    {
        token += QStringLiteral("%1").arg(QRandomGenerator::system()->generate(), 8, 16,
                                          QLatin1Char('0'));
    }
    return token;
}

bool ProcessSupervisor::launchProcess()
{
    const QString& executable = m_options.executablePath;
    if (!QFileInfo::exists(executable))
    {
        // 装错目录时不要反复重试：直接放弃并把原因交给业务层
        const QString message = m_options.texts.executableMissing.arg(core::toUserPath(executable));
        qCCritical(lcIpcSupervisor).noquote() << message;
        emit processError(message);
        return false;
    }

    m_token = generateToken();
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(m_options.tokenEnvironmentVariable, m_token);
    m_process->setProcessEnvironment(environment);
    m_process->setProgram(executable);
    m_process->setArguments(QStringList());
    m_process->start();
    qCInfo(lcIpcSupervisor) << "starting child process" << executable << "pid"
                            << m_process->processId();
    return true;
}

void ProcessSupervisor::onFailure(const QString& reason)
{
    // 统一收尾：记一次崩溃，预算内退避重启，超预算停止
    // 握手计时必须在退避前停掉：否则退避期间它还会超时一次，把同一轮失败报成协议错误
    m_handshakeTimer->stop();
    m_policy.recordCrash(QDateTime::currentMSecsSinceEpoch());
    if (m_policy.budgetExhausted())
    {
        qCWarning(lcIpcSupervisor) << "child process failed" << m_policy.crashCount()
                                   << "times in the budget window, giving up";
        emit processError(m_options.texts.gaveUp.arg(reason));
        setState(State::GaveUp);
        return;
    }
    const qint32 delay = m_policy.nextBackoffMs();
    qCWarning(lcIpcSupervisor) << "restarting child process in" << delay << "ms";
    setState(State::Restarting);
    m_backoffTimer->start(delay);
}

void ProcessSupervisor::stopProcess()
{
    if (m_process->state() == QProcess::NotRunning)
    {
        return;
    }
    qCInfo(lcIpcSupervisor) << "killing child process pid" << m_process->processId();
    m_process->kill();
}

void ProcessSupervisor::onProcessFinished(qint32 exitCode, QProcess::ExitStatus exitStatus)
{
    const bool normalClose = m_shuttingDown;
    m_shuttingDown = false;
    m_shutdownTimer->stop();

    qCInfo(lcIpcSupervisor) << "child process exited, code" << exitCode << "status"
                            << static_cast<qint32>(exitStatus);
    m_handshakeTimer->stop();
    // 先上报在途请求再断开：detach() 会清空待响应表，顺序反过来业务层就收不到失败
    m_channel->failAllPending(normalClose ? m_options.texts.closed : m_options.texts.exited);
    m_channel->detach();

    if (normalClose)
    {
        setState(State::Stopped);
        return;
    }
    onFailure(m_options.texts.crashed);
}

// ---- 连接与协议回调 ----

void ProcessSupervisor::onNewConnection()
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
            // 同一时刻只允许一个子进程：后来的连接直接拒绝，防止其他进程抢占
            qCWarning(lcIpcSupervisor) << "rejecting an extra connection on" << m_options.pipeName;
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        qCInfo(lcIpcSupervisor) << "child process connected, waiting for"
                                << m_options.channel.helloMethod;
        m_channel->attach(socket, m_token);
    }
}

void ProcessSupervisor::onChannelDisconnected()
{
    // 连接断开时把在途请求标记为失败：detach() 会直接清空待响应表，
    // 不先上报的话业务层的命令会静默消失
    const bool wasReady = m_state == State::Ready;
    m_channel->failAllPending(m_options.texts.disconnected);
    m_channel->detach();
    // 只有握手完成后的断开才能归因为子进程：握手阶段断开的可能是别的进程抢连了管道，
    // 此时结束正在启动的子进程等于把它误杀并记一次崩溃；交给握手超时决定
    if (!wasReady)
    {
        qCWarning(lcIpcSupervisor)
            << "connection closed before handshake, waiting for the handshake timer";
        return;
    }
    // 正常关闭时由 shutdown 定时器兜底；其余情况立刻结束进程，让退出逻辑排重启
    if (!m_shuttingDown && m_process->state() != QProcess::NotRunning)
    {
        qCWarning(lcIpcSupervisor) << "child process closed the pipe, terminating it";
        stopProcess();
    }
}

void ProcessSupervisor::failProtocol(const QString& reason)
{
    qCWarning(lcIpcSupervisor).noquote() << "child process failure:" << reason;
    m_handshakeTimer->stop();
    m_channel->failAllPending(reason);
    m_channel->detach();
    stopProcess();
}

void ProcessSupervisor::onHandshakeSucceeded(qint32 peerPid, const QJsonObject& helloParams)
{
    m_handshakeTimer->stop();
    if (m_shuttingDown || m_state == State::Stopped || m_state == State::GaveUp)
    {
        // 关闭流程或终态里迟到的握手：不再进入 Ready，按断开收尾
        qCInfo(lcIpcSupervisor) << "ignoring handshake while" << static_cast<qint32>(m_state);
        m_channel->failAllPending(m_options.texts.disconnected);
        m_channel->detach();
        return;
    }
    // 一次成功的握手说明子进程恢复可用：退避档位回到初始值（崩溃预算窗口不变）
    m_policy.resetBackoff();
    m_helloParams = helloParams;
    if (m_handshakeClock.isValid())
    {
        // 冷启动耗时进日志：这个值逼近握手超时就说明该放宽超时，而不是让子进程被杀掉重启
        qCInfo(lcIpcSupervisor).noquote()
            << "handshake completed in" << m_handshakeClock.elapsed() << "ms, peer pid" << peerPid;
    }
    setState(State::Ready);
    m_channel->startHeartbeat();
    emit ready(peerPid, m_helloParams);
}

void ProcessSupervisor::logProcessOutput(const QByteArray& data, bool stdErr)
{
    const QStringList lines =
        QString::fromLocal8Bit(data).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines)
    {
        if (stdErr)
        {
            qCWarning(lcIpcSupervisor).noquote() << "child[err]:" << line.trimmed();
        }
        else
        {
            qCInfo(lcIpcSupervisor).noquote() << "child:" << line.trimmed();
        }
    }
}

QString processStateName(ProcessSupervisor::State state)
{
    switch (state)
    {
        case ProcessSupervisor::State::Stopped:
            return QStringLiteral("stopped");
        case ProcessSupervisor::State::Starting:
            return QStringLiteral("starting");
        case ProcessSupervisor::State::Ready:
            return QStringLiteral("ready");
        case ProcessSupervisor::State::Restarting:
            return QStringLiteral("restarting");
        case ProcessSupervisor::State::GaveUp:
            return QStringLiteral("gaveUp");
    }
    return QStringLiteral("unknown");
}
}  // namespace my_dock::ipc
