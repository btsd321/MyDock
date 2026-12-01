/**
 * @file   ChildConnection.cpp
 * @brief  子进程侧连接的实现：令牌握手、分帧读写、按方法名分发、父进程监视。
 *
 * @details
 * 收发路径都在事件循环里完成，没有任何阻塞等待：
 * - 写：`FrameCodec::encode()` 组帧后交给 `QLocalSocket::write()`（只是入队）；
 * - 读：`readyRead` 累积到缓冲区，循环 `FrameCodec::decode()` 直到 `NeedMoreData`，
 *   任何非 `Ok` 结果都直接 `requestExit()`（不做重同步）；
 * - 退出：`requestExit()` 只生效一次，避免断线与协议错误叠着报两遍。
 *
 * @note `OpenProcess(SYNCHRONIZE)` 的句柄在 `releaseParentWatch()` 里先销毁
 *       `QWinEventNotifier` 再 `CloseHandle`：注销等待依赖句柄仍然有效。
 */
#include <QCoreApplication>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QTimer>
#include <QtGlobal>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>

#include <QWinEventNotifier>

#include <tlhelp32.h>
#endif

#include "ipc/ChildConnection.hpp"

Q_LOGGING_CATEGORY(lcIpcChild, "mydock.ipc.child")

namespace my_dock::ipc
{
qint64 parentProcessId()
{
#ifdef Q_OS_WIN
    // Toolhelp 快照：找自己的 PID，取它记录的父进程 PID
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

ChildConnection::ChildConnection(const Options& options, QObject* parent)
    : QObject(parent), m_options(options), m_codec(options.codec)
{
    m_socket = new QLocalSocket(this);
    connect(m_socket, &QLocalSocket::connected, this, &ChildConnection::sendHello);
    connect(m_socket, &QLocalSocket::readyRead, this, &ChildConnection::onSocketReadyRead);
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
                requestExit(1, QStringLiteral("握手超时（%1 ms 内没有收到 %2 的响应）")
                                   .arg(m_options.handshakeTimeoutMs)
                                   .arg(m_options.helloMethod));
            });
}

ChildConnection::~ChildConnection()
{
    releaseParentWatch();
}

void ChildConnection::setRequestHandler(RequestHandler handler)
{
    m_requestHandler = std::move(handler);
}

void ChildConnection::setShutdownHandler(std::function<void()> handler)
{
    m_shutdownHandler = std::move(handler);
}

const ChildConnection::Options& ChildConnection::options() const
{
    return m_options;
}

bool ChildConnection::start(QString* error)
{
    // 重入保护：重复调用会重新 watchParent()，把上一个父进程句柄与通知器覆盖成泄漏状态
    if (m_socket->state() != QLocalSocket::UnconnectedState || m_exitSent)
    {
        const QString reason = QStringLiteral("连接已启动或正在退出，不能重复 start()");
        qCWarning(lcIpcChild).noquote() << reason;
        if (error != nullptr)
        {
            *error = reason;
        }
        return false;
    }

    // 令牌：先取显式传入的，再从环境变量读；读到就立刻删除
    m_token = m_options.token;
    const QByteArray tokenName = m_options.tokenEnvironmentVariable.toUtf8();
    const QString environmentToken =
        tokenName.isEmpty() ? QString() : qEnvironmentVariable(tokenName.constData());
    if (!environmentToken.isEmpty())
    {
        qunsetenv(tokenName.constData());
        qCDebug(lcIpcChild) << "token read from environment and removed";
    }
    if (m_token.isEmpty())
    {
        m_token = environmentToken;
    }
    if (m_token.isEmpty())
    {
        // 用户双击 exe：没有令牌就什么事都不做
        const QString reason =
            QStringLiteral("没有令牌（%1 未设置）").arg(m_options.tokenEnvironmentVariable);
        qCInfo(lcIpcChild).noquote() << reason;
        if (error != nullptr)
        {
            *error = reason;
        }
        return false;
    }

    if (m_options.watchParentProcess)
    {
        watchParent(m_options.parentProcessId);
    }

    qCInfo(lcIpcChild) << "connecting to pipe" << m_options.pipeName;
    m_socket->connectToServer(m_options.pipeName);
    return true;
}

bool ChildConnection::isReady() const
{
    return m_ready;
}

QString ChildConnection::pipeName() const
{
    return m_options.pipeName;
}

bool ChildConnection::sendEvent(const QString& method, const QJsonObject& params)
{
    if (!m_ready || m_exitSent)
    {
        qCWarning(lcIpcChild) << "dropping event before handshake:" << method;
        return false;
    }
    if (m_options.inboundMethods.contains(method))
    {
        // 方向写错是代码缺陷：事件只能是子进程 → 父进程的方法
        qCWarning(lcIpcChild) << "refusing to send parent-to-child method as event:" << method;
        return false;
    }
    return writeMessage(FrameCodec::event(method, params));
}

bool ChildConnection::writeMessage(const Message& message)
{
    if (m_socket == nullptr || m_socket->state() != QLocalSocket::ConnectedState)
    {
        qCWarning(lcIpcChild) << "cannot write, pipe is not connected";
        return false;
    }
    const QByteArray frame = m_codec.encode(message);
    if (m_socket->write(frame) != frame.size())
    {
        // 短写说明只发出了半帧：字节流已经失步，对端下一帧必然解码失败。
        // 不能只返回 false 让调用方继续写，直接按致命错误断开
        requestExit(1, QStringLiteral("管道写入不完整，字节流已失步"));
        return false;
    }
    return true;
}

void ChildConnection::sendHello()
{
    // 握手帧：调用方的业务参数在前，协议字段由本类覆盖写入，避免业务层误填
    QJsonObject params = m_options.helloParams;
    params.insert(QStringLiteral("protocol"), m_options.codec.protocolVersion);
    params.insert(QStringLiteral("token"), m_token);
    params.insert(QStringLiteral("pid"), QCoreApplication::applicationPid());

    m_handshakeRequestId = 1;
    if (!writeMessage(FrameCodec::request(m_options.helloMethod, m_handshakeRequestId, params)))
    {
        requestExit(1, QStringLiteral("无法发送 %1").arg(m_options.helloMethod));
        return;
    }
    qCDebug(lcIpcChild) << "hello sent, waiting for parent";
    m_handshakeTimer->start();
}

void ChildConnection::onSocketReadyRead()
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
        const FrameCodec::Result result = m_codec.decode(m_receiveBuffer, &message);
        if (result == FrameCodec::Result::NeedMoreData)
        {
            return;
        }
        if (result != FrameCodec::Result::Ok)
        {
            // magic / 版本 / flags / 超限 / 坏 JSON / 坏信封一律直接断开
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

void ChildConnection::handleMessage(const Message& message)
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
            // 事件方向是子进程 → 父进程，收到反方向的事件同样视为协议错误
            requestExit(1, QStringLiteral("收到反方向事件：%1").arg(message.method));
            return;
    }
}

void ChildConnection::handleRequest(const Message& message)
{
    if (!m_ready)
    {
        // 握手完成前父进程只可能回一条响应，任何请求都说明它没按协议走
        requestExit(1, QStringLiteral("握手完成前收到请求：%1").arg(message.method));
        return;
    }

    if (m_options.outboundMethods.contains(message.method))
    {
        // 反方向请求：子进程 → 父进程的方法被当作请求发来，按协议错误断开
        requestExit(1, QStringLiteral("收到反方向请求：%1").arg(message.method));
        return;
    }

    // 心跳与关闭方法有专用语义，先于 inboundMethods 判定：调用方只登记业务方法时，
    // 关闭请求也不能被回成 unknown_method（否则父进程等不到响应会直接 kill）
    if (!m_options.pingMethod.isEmpty() && message.method == m_options.pingMethod)
    {
        writeMessage(FrameCodec::response(message.id));
        return;
    }

    if (!m_options.shutdownMethod.isEmpty() && message.method == m_options.shutdownMethod)
    {
        // 先让子进程落盘，再回响应，然后退出
        if (m_shutdownHandler)
        {
            m_shutdownHandler();
        }
        writeMessage(FrameCodec::response(message.id));
        requestExit(0, QStringLiteral("收到 %1").arg(message.method));
        return;
    }

    if (!m_options.inboundMethods.contains(message.method))
    {
        // 不认识的方法回错误码，不断开
        writeMessage(FrameCodec::errorResponse(message.id, errorUnknownMethod(),
                                               QStringLiteral("未知方法：%1").arg(message.method)));
        return;
    }

    if (!m_requestHandler)
    {
        writeMessage(FrameCodec::errorResponse(message.id, errorUnknownMethod(),
                                               QStringLiteral("宿主没有注册请求处理器")));
        return;
    }

    const Reply reply = m_requestHandler(message.method, message.params);
    if (reply.ok)
    {
        writeMessage(FrameCodec::response(message.id, reply.result));
        return;
    }
    writeMessage(FrameCodec::errorResponse(message.id, reply.code, reply.message));
}

void ChildConnection::handleResponse(const Message& message)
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
        requestExit(
            1, QStringLiteral("握手被拒绝（%1）：%2").arg(message.errorCode, message.errorMessage));
        return;
    }

    m_handshakeTimer->stop();
    m_ready = true;
    qCInfo(lcIpcChild) << "handshake accepted by parent";
    emit ready();
}

void ChildConnection::requestExit(qint32 exitCode, const QString& reason)
{
    if (m_exitSent)
    {
        return;
    }
    m_exitSent = true;
    m_handshakeTimer->stop();
    if (exitCode == 0)
    {
        qCInfo(lcIpcChild).noquote() << "leaving:" << reason;
    }
    else
    {
        qCWarning(lcIpcChild).noquote() << "leaving:" << reason;
    }
    // 先尽量写出待发字节再断开：关闭方法的响应必须真的发出去。
    // flush() 不阻塞，只是把缓冲区推给操作系统；随后 disconnectFromServer() 会等写完再关。
    m_socket->flush();
    m_socket->disconnectFromServer();
    emit exitRequested(exitCode, reason);
}

bool ChildConnection::watchParent(qint64 processId)
{
#ifdef Q_OS_WIN
    const qint64 parentId = processId > 0 ? processId : parentProcessId();
    if (parentId <= 0)
    {
        // 探测失败只影响孤儿防护，不影响连通性：记一条 warning 继续
        qCWarning(lcIpcChild) << "cannot resolve parent process id, parent watch disabled";
        return false;
    }

    const HANDLE handle = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(parentId));
    if (handle == nullptr)
    {
        qCWarning(lcIpcChild) << "cannot open parent process" << parentId
                              << "for synchronization, parent watch disabled";
        return false;
    }

    m_parentHandle = handle;
    m_parentWatcher = new QWinEventNotifier(handle, this);
    connect(m_parentWatcher, &QWinEventNotifier::activated, this,
            [this]()
            {
                // 父进程结束：句柄进入有信号状态，子进程也退出，避免留下孤儿
                requestExit(0, QStringLiteral("父进程已结束"));
            });
    m_parentWatcher->setEnabled(true);
    qCDebug(lcIpcChild) << "watching parent process" << parentId;
    return true;
#else
    Q_UNUSED(processId);
    return false;
#endif
}

void ChildConnection::releaseParentWatch()
{
#ifdef Q_OS_WIN
    // 顺序不能反：QWinEventNotifier 注销等待时句柄必须还有效
    delete m_parentWatcher;
    m_parentWatcher = nullptr;
    if (m_parentHandle != nullptr)
    {
        ::CloseHandle(static_cast<HANDLE>(m_parentHandle));
        m_parentHandle = nullptr;
    }
#endif
}
}  // namespace my_dock::ipc
