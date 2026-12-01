/**
 * @file   ProtocolChannel.cpp
 * @brief  协议通道的实现：分帧、握手、请求表、心跳与事件分发。
 *
 * @details
 * 收：`readyRead` 累积到 `m_receiveBuffer`，循环 `FrameCodec::decode()` 直到 `NeedMoreData`；
 * 发：`writeMessage()` 组帧后交给 `QLocalSocket::write()`（只是入队，不阻塞）。
 *
 * @note 成功路径（每帧都会走）不记日志：协议层不该在正常运行里刷日志。
 *
 * @warning 本类只发信号、不杀进程：`protocolViolation()` / `heartbeatLost()` 之后连接即作废，
 *          由监督者统一断开并结束子进程。
 */
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QTimer>
#include <QtGlobal>
#include <limits>
#include <utility>

#include "ipc/ProtocolChannel.hpp"

Q_LOGGING_CATEGORY(lcIpcChannel, "mydock.ipc.channel")

namespace my_dock::ipc
{
namespace
{
/**
 * @brief 读一个整数字段。
 * @param object 源对象。
 * @param key 键名。
 * @param fallback 缺失、类型不符或越界时的默认值。
 * @return 读到的整数。
 */
qint32 intFromObject(const QJsonObject& object, const QString& key, qint32 fallback)
{
    const QJsonValue value = object.value(key);
    if (!value.isDouble())
    {
        return fallback;
    }
    const qreal number = value.toDouble();
    if (number < static_cast<qreal>(std::numeric_limits<qint32>::min()) ||
        number > static_cast<qreal>(std::numeric_limits<qint32>::max()))
    {
        return fallback;
    }
    return static_cast<qint32>(number);
}
}  // namespace

ProtocolChannel::ProtocolChannel(const Options& options, QObject* parent)
    : QObject(parent), m_options(options), m_codec(options.codec)
{
    m_pingTimer = new QTimer(this);
    connect(m_pingTimer, &QTimer::timeout, this, &ProtocolChannel::sendPing);

    m_pingTimeoutTimer = new QTimer(this);
    m_pingTimeoutTimer->setSingleShot(true);
    connect(m_pingTimeoutTimer, &QTimer::timeout, this, &ProtocolChannel::onPingTimeout);
}

ProtocolChannel::~ProtocolChannel()
{
    detach();
}

void ProtocolChannel::attach(QLocalSocket* socket, const QString& expectedToken)
{
    detach();
    if (socket == nullptr)
    {
        return;
    }
    m_expectedToken = expectedToken;
    m_socket = socket;
    m_socket->setParent(this);
    m_ready = false;
    m_receiveBuffer.clear();
    connect(m_socket, &QLocalSocket::readyRead, this, &ProtocolChannel::onReadyRead);
    connect(m_socket, &QLocalSocket::disconnected, this,
            [this]()
            {
                qCInfo(lcIpcChannel) << "pipe disconnected";
                emit disconnected();
            });
}

void ProtocolChannel::detach()
{
    stopHeartbeat();
    m_ready = false;
    m_receiveBuffer.clear();
    m_pendingPingId = 0;
    m_consecutivePingTimeouts = 0;

    // 待响应请求的定时器随表一起释放；不发 requestFailed（调用方决定要不要上报）
    for (const PendingCall& call : std::as_const(m_pending))
    {
        if (call.timer != nullptr)
        {
            call.timer->stop();
            call.timer->deleteLater();
        }
    }
    m_pending.clear();

    if (m_socket != nullptr)
    {
        // 先摘指针再断开信号：否则 disconnected 会在收尾过程中重入
        QLocalSocket* socket = m_socket;
        m_socket = nullptr;
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
}

bool ProtocolChannel::isReady() const
{
    return m_ready;
}

bool ProtocolChannel::hasConnection() const
{
    return m_socket != nullptr;
}

void ProtocolChannel::startHeartbeat()
{
    if (m_socket == nullptr)
    {
        return;
    }
    m_consecutivePingTimeouts = 0;
    m_pingTimer->start(m_options.pingIntervalMs);
}

void ProtocolChannel::stopHeartbeat()
{
    m_pingTimer->stop();
    m_pingTimeoutTimer->stop();
    m_pendingPingId = 0;
    m_consecutivePingTimeouts = 0;
}

qint32 ProtocolChannel::nextRequestId()
{
    const qint32 current = m_nextRequestId;
    m_nextRequestId =
        (m_nextRequestId == std::numeric_limits<qint32>::max()) ? 1 : (m_nextRequestId + 1);
    return current;
}

bool ProtocolChannel::writeMessage(const Message& message)
{
    if (m_socket == nullptr || m_socket->state() != QLocalSocket::ConnectedState)
    {
        return false;
    }
    const QByteArray frame = m_codec.encode(message);
    return m_socket->write(frame) == frame.size();
}

bool ProtocolChannel::sendRequest(const QString& method, const QJsonObject& params,
                                  bool withTimeout, qint32* id)
{
    // 方向校验：方法名必须是父进程 → 子进程方向。debug 里直接暴露代码缺陷（漏登记、
    // 拼错或把事件名当请求发）；release 里仍会发出，由子进程按协议错误断开
    Q_ASSERT_X(m_options.outboundMethods.contains(method), "ProtocolChannel::sendRequest",
               "method is not listed in Options::outboundMethods");
    if (!m_ready || m_socket == nullptr)
    {
        emit requestFailed(method, errorNotReady(), m_options.notReadyMessage);
        return false;
    }

    const qint32 requestId = nextRequestId();
    PendingCall call;
    call.method = method;
    call.params = params;
    if (withTimeout)
    {
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        timer->setInterval(m_options.requestTimeoutMs);
        connect(timer, &QTimer::timeout, this,
                [this, requestId]()
                {
                    onRequestTimeout(requestId);
                });
        timer->start();
        call.timer = timer;
    }
    m_pending.insert(requestId, call);

    if (!writeMessage(FrameCodec::request(method, requestId, params)))
    {
        takePendingCall(requestId, nullptr);
        emit requestFailed(method, errorIo(), QStringLiteral("写入管道失败"));
        emit protocolViolation(QStringLiteral("写入管道失败：%1").arg(method));
        return false;
    }
    if (id != nullptr)
    {
        *id = requestId;
    }
    return true;
}

void ProtocolChannel::failAllPending(const QString& reason)
{
    const QList<qint32> ids = m_pending.keys();
    for (const qint32 id : ids)
    {
        PendingCall call;
        if (!takePendingCall(id, &call))
        {
            continue;
        }
        if (!m_options.shutdownMethod.isEmpty() && call.method == m_options.shutdownMethod)
        {
            // 正常关闭时这条请求本来就不会有结果，不该报成失败
            continue;
        }
        emit requestFailed(call.method, errorDisconnected(), reason);
    }
}

bool ProtocolChannel::takePendingCall(qint32 id, PendingCall* call)
{
    const auto iterator = m_pending.find(id);
    if (iterator == m_pending.end())
    {
        return false;
    }
    if (iterator->timer != nullptr)
    {
        iterator->timer->stop();
        // 可能正处在它自己的 timeout 回调里：deleteLater 比 delete 安全
        iterator->timer->deleteLater();
    }
    if (call != nullptr)
    {
        *call = iterator.value();
        call->timer = nullptr;
    }
    m_pending.erase(iterator);
    return true;
}

void ProtocolChannel::onRequestTimeout(qint32 id)
{
    PendingCall call;
    if (!takePendingCall(id, &call))
    {
        return;
    }
    qCWarning(lcIpcChannel) << "request timed out:" << call.method;
    emit requestFailed(call.method, errorTimeout(), m_options.timeoutMessage);
    // 请求超时说明子进程可能卡死，按协议错误处理（由监督者结束并重启）
    emit protocolViolation(QStringLiteral("请求超时：%1").arg(call.method));
}

void ProtocolChannel::onReadyRead()
{
    if (m_socket == nullptr)
    {
        return;
    }
    m_receiveBuffer.append(m_socket->readAll());
    while (!m_receiveBuffer.isEmpty() && m_socket != nullptr)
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
            emit protocolViolation(
                QStringLiteral("协议帧不合法（decode 返回 %1）").arg(static_cast<qint32>(result)));
            return;
        }
        handleMessage(message);
    }
}

void ProtocolChannel::handleMessage(const Message& message)
{
    switch (message.type)
    {
        case MessageType::Request:
            if (m_ready)
            {
                // 握手完成后子进程只允许发事件与响应，请求一律视为协议错误
                emit protocolViolation(
                    QStringLiteral("握手完成后收到请求：%1").arg(message.method));
                return;
            }
            handleHello(message);
            return;
        case MessageType::Response:
            if (!m_ready)
            {
                emit protocolViolation(QStringLiteral("握手完成前收到响应"));
                return;
            }
            handleResponse(message);
            return;
        case MessageType::Event:
            if (!m_ready)
            {
                emit protocolViolation(
                    QStringLiteral("握手完成前收到事件：%1").arg(message.method));
                return;
            }
            handleEvent(message);
            return;
    }
}

void ProtocolChannel::handleHello(const Message& message)
{
    if (message.method != m_options.helloMethod)
    {
        emit protocolViolation(
            QStringLiteral("第一帧不是 %1：%2").arg(m_options.helloMethod, message.method));
        return;
    }

    const QJsonObject params = message.params;
    const qint32 expectedProtocol = m_options.codec.protocolVersion;
    const qint32 protocol = intFromObject(params, QStringLiteral("protocol"), -1);
    if (protocol != expectedProtocol)
    {
        emit protocolViolation(QStringLiteral("协议版本不匹配（%1 %2，%3 %4）")
                                   .arg(m_options.peerLabel)
                                   .arg(protocol)
                                   .arg(m_options.selfLabel)
                                   .arg(expectedProtocol));
        return;
    }
    const QString token = params.value(QStringLiteral("token")).toString();
    if (token.isEmpty() || token != m_expectedToken)
    {
        emit protocolViolation(QStringLiteral("握手令牌不匹配"));
        return;
    }

    QJsonObject result;
    result.insert(QStringLiteral("ok"), true);
    if (!writeMessage(FrameCodec::response(message.id, result)))
    {
        emit protocolViolation(QStringLiteral("无法写入握手响应"));
        return;
    }

    m_ready = true;
    const qint32 peerPid = intFromObject(params, QStringLiteral("pid"), 0);
    qCInfo(lcIpcChannel) << "handshake accepted, peer pid" << peerPid;
    // 令牌是传输层的凭据：只在本类里比对，不随握手参数进入业务层（避免写日志或诊断时泄漏）
    QJsonObject businessParams = params;
    businessParams.remove(QStringLiteral("token"));
    emit handshakeSucceeded(peerPid, businessParams);
}

void ProtocolChannel::handleResponse(const Message& message)
{
    // 心跳响应：不走通用请求表，单独复位连续超时计数
    if (m_pendingPingId != 0 && message.id == m_pendingPingId)
    {
        m_pendingPingId = 0;
        m_pingTimeoutTimer->stop();
        m_consecutivePingTimeouts = 0;
        return;
    }

    PendingCall call;
    if (!takePendingCall(message.id, &call))
    {
        // 迟到的响应（请求已超时、子进程随后才回）只记日志，不因此断开
        qCWarning(lcIpcChannel) << "ignoring response for unknown id" << message.id;
        return;
    }

    if (!message.ok)
    {
        emit requestFailed(call.method, message.errorCode, message.errorMessage);
        return;
    }
    emit responseReceived(call.method, call.params, message.result);
}

void ProtocolChannel::handleEvent(const Message& message)
{
    if (m_options.outboundMethods.contains(message.method))
    {
        emit protocolViolation(QStringLiteral("%1发来 %2→%1方向的事件：%3")
                                   .arg(m_options.peerLabel, m_options.selfLabel, message.method));
        return;
    }
    if (!m_options.inboundEvents.contains(message.method))
    {
        // 不认识的事件只记日志：事件没有响应通道，为它断开得不偿失
        qCWarning(lcIpcChannel) << "ignoring unknown event:" << message.method;
        return;
    }
    emit eventReceived(message.method, message.params);
}

void ProtocolChannel::sendPing()
{
    if (!m_ready || m_socket == nullptr)
    {
        return;
    }
    m_pendingPingId = nextRequestId();
    if (!writeMessage(FrameCodec::request(m_options.pingMethod, m_pendingPingId)))
    {
        emit protocolViolation(QStringLiteral("心跳写入失败"));
        return;
    }
    m_pingTimeoutTimer->start(m_options.pingTimeoutMs);
}

void ProtocolChannel::onPingTimeout()
{
    m_consecutivePingTimeouts += 1;
    qCWarning(lcIpcChannel) << "heartbeat timeout" << m_consecutivePingTimeouts << "of"
                            << m_options.maxPingTimeouts;
    if (m_consecutivePingTimeouts < m_options.maxPingTimeouts)
    {
        // 还有机会：下一次心跳会重新计时
        return;
    }
    // 先取出次数再停心跳：stopHeartbeat() 会把计数清零，否则信号里永远是 0
    const qint32 lostCount = m_consecutivePingTimeouts;
    stopHeartbeat();
    emit heartbeatLost(lostCount);
}
}  // namespace my_dock::ipc
