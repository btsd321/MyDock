/**
 * @file   HostConnection.cpp
 * @brief  宿主侧连接与请求分发的实现：令牌握手、分帧读写、父进程监视。
 *
 * @details
 * 收发路径都在事件循环里完成，没有任何阻塞等待：
 * - 写：`WidgetCodec::encode()` 组帧后交给 `QLocalSocket::write()`（只是入队）；
 * - 读：`readyRead` 累积到缓冲区，循环 `WidgetCodec::decode()` 直到 `NeedMoreData`，
 *   任何非 `Ok` 结果都直接 `requestExit()`（契约 §3：不做重同步）；
 * - 退出：`requestExit()` 只生效一次，避免断线与协议错误叠着报两遍。
 *
 * @note
 * - 管道名、用户名与会话号的推导放在本文件（`widgetHostPipeName()`），dock 侧的
 *   `HostSupervisor` 也调用它，两端不存在两份命名逻辑。
 * - `OpenProcess(SYNCHRONIZE)` 的句柄在 `releaseDockWatch()` 里先销毁
 *   `QWinEventNotifier` 再 `CloseHandle`：注销注销等待依赖句柄仍然有效。
 *
 * @warning 本文件不认识 `WidgetStore`：`widget.*` 的语义经 `HostRequestHandler` 注入，
 *          连接层只负责协议。
 */
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QStringList>
#include <QTimer>
#include <QtGlobal>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>

#include <QWinEventNotifier>

#include <tlhelp32.h>
#endif

#include "widgets/host/HostConnection.hpp"

Q_LOGGING_CATEGORY(lcHostConnection, "mydock.widgets.host")

namespace my_dock::widgets
{
namespace
{
/**
 * @brief 判断环境里是否有可用的用户名。
 * @param name 候选名字。
 * @return 非空返回 true。
 */
bool isUsableName(const QString& name)
{
    return !name.trimmed().isEmpty();
}

/**
 * @brief 取 `USERPROFILE` 目录名作为用户名兜底。
 * @return 目录名；取不到时返回空串。
 */
QString userNameFromProfile()
{
    const QString profile = qEnvironmentVariable("USERPROFILE");
    if (profile.isEmpty())
    {
        return QString();
    }
    return QDir(profile).dirName();
}
}  // namespace

QString currentUserName()
{
    // 先环境变量：dock 拉起宿主时环境被继承，两端必然算出同一个名字
    const QString fromEnvironment = qEnvironmentVariable("USERNAME");
    if (isUsableName(fromEnvironment))
    {
        return fromEnvironment.trimmed();
    }
    // 降级一：用户配置目录名（域账号等场景 USERNAME 偶尔缺失）
    const QString fromProfile = userNameFromProfile();
    if (isUsableName(fromProfile))
    {
        return fromProfile.trimmed();
    }
    // 降级二：固定占位名。宁可两端都算成 "user" 也不要抛错，否则整个宿主起不来
    return QStringLiteral("user");
}

QString currentSessionId()
{
#ifdef Q_OS_WIN
    DWORD sessionId = 0;
    // 与 KDSingleApplication 单实例套接字的口径一致：当前进程所在会话
    if (::ProcessIdToSessionId(::GetCurrentProcessId(), &sessionId) != FALSE)
    {
        return QString::number(static_cast<qulonglong>(sessionId));
    }
    // 降级一：活动控制台会话号；服务或会话 0 下可能不可用
    const DWORD consoleSession = ::WTSGetActiveConsoleSessionId();
    if (consoleSession != 0xFFFFFFFFU)
    {
        return QString::number(static_cast<qulonglong>(consoleSession));
    }
#endif
    // 降级二：固定 0。两端都会走到这里，名字依旧一致
    return QStringLiteral("0");
}

QString widgetHostPipeName()
{
    return widgetHostPipePrefix() + QLatin1Char('-') + currentUserName() + QLatin1Char('-') +
           currentSessionId();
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

qint64 parentProcessId()
{
#ifdef Q_OS_WIN
    // Toolhelp 快照：找自己的 PID，取它记录的父进程 PID。
    // 宿主由 dock 用 QProcess 拉起，父进程就是 dock，因此不需要额外传参。
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        return 0;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    const DWORD selfId = ::GetCurrentProcessId();
    qint64 parentId = 0;
    if (::Process32FirstW(snapshot, &entry) != FALSE)
    {
        do
        {
            if (entry.th32ProcessID == selfId)
            {
                parentId = static_cast<qint64>(entry.th32ParentProcessID);
                break;
            }
        } while (::Process32NextW(snapshot, &entry) != FALSE);
    }
    ::CloseHandle(snapshot);
    return parentId;
#else
    return 0;
#endif
}

HostConnection::HostConnection(QObject* parent) : HostConnection(Options{}, parent)
{
}

HostConnection::HostConnection(const Options& options, QObject* parent)
    : QObject(parent), m_options(options)
{
    m_pipeName = m_options.pipeName.isEmpty() ? widgetHostPipeName() : m_options.pipeName;

    m_socket = new QLocalSocket(this);
    connect(m_socket, &QLocalSocket::connected, this, &HostConnection::sendHello);
    connect(m_socket, &QLocalSocket::readyRead, this, &HostConnection::onSocketReadyRead);
    connect(m_socket, &QLocalSocket::disconnected, this,
            [this]()
            {
                requestExit(0, QStringLiteral("管道已断开"));
            });
    // errorOccurred 与 disconnected 可能先后都来：requestExit() 只生效一次
    connect(m_socket, &QLocalSocket::errorOccurred, this,
            [this](QLocalSocket::LocalSocketError error)
            {
                requestExit(1, QStringLiteral("管道错误（%1）：%2")
                                   .arg(static_cast<qint32>(error))
                                   .arg(m_socket->errorString()));
            });

    m_handshakeTimer = new QTimer(this);
    m_handshakeTimer->setSingleShot(true);
    m_handshakeTimer->setInterval(m_options.handshakeTimeoutMs);
    connect(m_handshakeTimer, &QTimer::timeout, this,
            [this]()
            {
                requestExit(1, QStringLiteral("握手超时（%1 ms 内没有收到 host.hello 的响应）")
                                   .arg(m_options.handshakeTimeoutMs));
            });
}

HostConnection::~HostConnection()
{
    releaseDockWatch();
}

void HostConnection::setRequestHandler(HostRequestHandler handler)
{
    m_requestHandler = std::move(handler);
}

void HostConnection::setShutdownHandler(std::function<void()> handler)
{
    m_shutdownHandler = std::move(handler);
}

QString HostConnection::hostVersion() const
{
    return m_options.hostVersion;
}

bool HostConnection::start(QString* error)
{
    // 令牌：先取显式传入的，再从环境变量读；读到就立刻删除（契约 §2）
    m_token = m_options.token;
    const QByteArray tokenName = tokenEnvironmentVariable().toUtf8();
    const QString environmentToken = qEnvironmentVariable(tokenName.constData());
    if (!environmentToken.isEmpty())
    {
        qunsetenv(tokenName.constData());
        qCDebug(lcHostConnection) << "widget token read from environment and removed";
    }
    if (m_token.isEmpty())
    {
        m_token = environmentToken;
    }
    if (m_token.isEmpty())
    {
        // 用户双击 exe：没有令牌就什么事都不做（契约 §1）
        const QString reason =
            QStringLiteral("没有小部件令牌（%1 未设置）").arg(tokenEnvironmentVariable());
        qCInfo(lcHostConnection).noquote() << reason;
        if (error != nullptr)
        {
            *error = reason;
        }
        return false;
    }

    if (m_options.watchDockProcess)
    {
        watchDockProcess(m_options.dockProcessId);
    }

    qCInfo(lcHostConnection) << "connecting to widget pipe" << m_pipeName;
    m_socket->connectToServer(m_pipeName);
    return true;
}

bool HostConnection::isReady() const
{
    return m_ready;
}

QString HostConnection::pipeName() const
{
    return m_pipeName;
}

bool HostConnection::sendEvent(WidgetMethod method, const QJsonObject& params)
{
    if (!m_ready || m_exitSent)
    {
        qCWarning(lcHostConnection) << "dropping event before handshake:" << methodName(method);
        return false;
    }
    if (isDockToHost(method))
    {
        // 方向写错是代码缺陷：事件只能是宿主 → dock 的方法
        qCWarning(lcHostConnection)
            << "refusing to send dock-to-host method as event:" << methodName(method);
        return false;
    }
    return writeMessage(WidgetCodec::event(method, params));
}

bool HostConnection::writeMessage(const Message& message)
{
    if (m_socket == nullptr || m_socket->state() != QLocalSocket::ConnectedState)
    {
        qCWarning(lcHostConnection) << "cannot write, pipe is not connected";
        return false;
    }
    const QByteArray frame = WidgetCodec::encode(message);
    if (m_socket->write(frame) != frame.size())
    {
        qCWarning(lcHostConnection) << "short write to widget pipe";
        return false;
    }
    return true;
}

void HostConnection::writeErrorResponse(qint32 id, ErrorCode code, QStringView errorMessage)
{
    writeMessage(WidgetCodec::errorResponse(id, code, errorMessage));
}

void HostConnection::sendHello()
{
    // 握手帧：协议版本、令牌、宿主版本、pid、宿主支持的类型
    QJsonArray types;
    for (const QString& typeName : m_options.widgetTypes)
    {
        types.append(typeName);
    }

    QJsonObject params;
    params.insert(QStringLiteral("protocol"), kProtocolVersion);
    params.insert(QStringLiteral("token"), m_token);
    params.insert(QStringLiteral("hostVersion"), m_options.hostVersion);
    params.insert(QStringLiteral("pid"), QCoreApplication::applicationPid());
    params.insert(QStringLiteral("widgetTypes"), types);

    m_handshakeRequestId = 1;
    if (!writeMessage(WidgetCodec::request(WidgetMethod::HostHello, m_handshakeRequestId, params)))
    {
        requestExit(1, QStringLiteral("无法发送 host.hello"));
        return;
    }
    qCDebug(lcHostConnection) << "host.hello sent, waiting for dock";
    m_handshakeTimer->start();
}

void HostConnection::onSocketReadyRead()
{
    if (m_exitSent)
    {
        // 已经注定退出：继续解析只会重复报错
        m_socket->readAll();
        return;
    }

    m_receiveBuffer.append(m_socket->readAll());
    while (!m_receiveBuffer.isEmpty())
    {
        Message message;
        const WidgetCodec::Result result = WidgetCodec::decode(m_receiveBuffer, &message);
        if (result == WidgetCodec::Result::NeedMoreData)
        {
            return;
        }
        if (result != WidgetCodec::Result::Ok)
        {
            // 契约 §3：magic / 版本 / flags / 超限 / 坏 JSON / 坏信封一律直接断开
            requestExit(
                1,
                QStringLiteral("协议帧不合法（decode 返回 %1）").arg(static_cast<qint32>(result)));
            return;
        }
        handleMessage(message);
        if (m_exitSent)
        {
            return;
        }
    }
}

void HostConnection::handleMessage(const Message& message)
{
    switch (message.type)
    {
        case MessageType::Request:
            handleRequest(message);
            return;
        case MessageType::Response:
            handleResponse(message);
            return;
        case MessageType::Event:
            // 事件方向是宿主 → dock，收到反方向的事件同样视为协议错误
            requestExit(1, QStringLiteral("收到反方向事件：%1").arg(message.method));
            return;
    }
}

void HostConnection::handleRequest(const Message& message)
{
    if (!m_ready)
    {
        // 握手完成前 dock 只可能回一条响应，任何请求都说明它没按协议走
        requestExit(1, QStringLiteral("握手完成前收到请求：%1").arg(message.method));
        return;
    }

    WidgetMethod method = WidgetMethod::HostPing;
    if (!parseMethod(message.method, &method))
    {
        // 不认识的方法回错误码，不断开（契约 §3）
        writeErrorResponse(message.id, ErrorCode::UnknownMethod,
                           QStringLiteral("未知方法：%1").arg(message.method));
        return;
    }

    if (!isDockToHost(method))
    {
        // 反方向请求：宿主 → dock 的方法被当作请求发来，按协议错误断开
        requestExit(1, QStringLiteral("收到反方向请求：%1").arg(methodName(method)));
        return;
    }

    if (method == WidgetMethod::HostPing)
    {
        writeMessage(WidgetCodec::response(message.id));
        return;
    }

    if (method == WidgetMethod::HostShutdown)
    {
        // 契约 §1：先让宿主落盘，再回响应，然后退出
        if (m_shutdownHandler)
        {
            m_shutdownHandler();
        }
        writeMessage(WidgetCodec::response(message.id));
        requestExit(0, QStringLiteral("收到 host.shutdown"));
        return;
    }

    if (!m_requestHandler)
    {
        writeErrorResponse(message.id, ErrorCode::UnknownMethod,
                           QStringLiteral("宿主没有注册请求处理器"));
        return;
    }

    const HostReply reply = m_requestHandler(method, message.params);
    if (reply.ok)
    {
        writeMessage(WidgetCodec::response(message.id, reply.result));
        return;
    }
    writeErrorResponse(message.id, reply.code, reply.message);
}

void HostConnection::handleResponse(const Message& message)
{
    if (m_ready)
    {
        // 握手后再收到响应没有对应请求：按协议错误处理，避免状态悄悄错位
        requestExit(1, QStringLiteral("收到非预期的响应（id %1）").arg(message.id));
        return;
    }
    if (message.id != m_handshakeRequestId)
    {
        requestExit(1, QStringLiteral("握手响应的 id 不匹配（%1）").arg(message.id));
        return;
    }

    if (!message.ok)
    {
        requestExit(1, QStringLiteral("握手被拒绝（%1）：%2")
                           .arg(errorCodeName(message.errorCode), message.errorMessage));
        return;
    }

    m_handshakeTimer->stop();
    m_ready = true;
    qCInfo(lcHostConnection) << "handshake accepted by dock";
    emit ready();
}

void HostConnection::requestExit(qint32 exitCode, const QString& reason)
{
    if (m_exitSent)
    {
        return;
    }
    m_exitSent = true;
    m_handshakeTimer->stop();
    if (exitCode == 0)
    {
        qCInfo(lcHostConnection).noquote() << "leaving:" << reason;
    }
    else
    {
        qCWarning(lcHostConnection).noquote() << "leaving:" << reason;
    }
    // 先尽量写出待发字节再断开：host.shutdown 的响应必须真的发出去。
    // flush() 不阻塞，只是把缓冲区推给操作系统；随后 disconnectFromServer() 会等写完再关。
    m_socket->flush();
    m_socket->disconnectFromServer();
    emit exitRequested(exitCode, reason);
}

bool HostConnection::watchDockProcess(qint64 dockProcessId)
{
#ifdef Q_OS_WIN
    const qint64 parentId = dockProcessId > 0 ? dockProcessId : parentProcessId();
    if (parentId <= 0)
    {
        // 探测失败只影响孤儿防护，不影响连通性：记一条 warning 继续
        qCWarning(lcHostConnection) << "cannot resolve dock process id, parent watch disabled";
        return false;
    }

    const HANDLE handle = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(parentId));
    if (handle == nullptr)
    {
        // dock 已经退出（或权限不足）：宿主没有存在的理由
        qCWarning(lcHostConnection) << "cannot open dock process" << parentId
                                    << "for synchronization, parent watch disabled";
        return false;
    }

    m_dockHandle = handle;
    m_dockProcessId = parentId;
    m_dockWatcher = new QWinEventNotifier(handle, this);
    connect(m_dockWatcher, &QWinEventNotifier::activated, this,
            [this]()
            {
                // dock 结束：句柄进入有信号状态，宿主也退出，避免留下孤儿
                requestExit(0, QStringLiteral("dock 进程已结束"));
            });
    m_dockWatcher->setEnabled(true);
    qCDebug(lcHostConnection) << "watching dock process" << parentId;
    return true;
#else
    Q_UNUSED(dockProcessId);
    return false;
#endif
}

void HostConnection::releaseDockWatch()
{
#ifdef Q_OS_WIN
    // 顺序不能反：QWinEventNotifier 注销等待时句柄必须还有效
    delete m_dockWatcher;
    m_dockWatcher = nullptr;
    if (m_dockHandle != nullptr)
    {
        ::CloseHandle(static_cast<HANDLE>(m_dockHandle));
        m_dockHandle = nullptr;
    }
#endif
}
}  // namespace my_dock::widgets
