/**
 * @file   HostProtocolChannel.cpp
 * @brief  协议通道的实现：分帧、握手、请求表、心跳与事件分发。
 *
 * @details
 * 收：`readyRead` 累积到 `m_receiveBuffer`，循环 `WidgetCodec::decode()` 直到 `NeedMoreData`；
 * 发：`writeMessage()` 组帧后交给 `QLocalSocket::write()`（只是入队，不阻塞）。
 *
 * @note
 * - 失败路径的日志分类固定 `mydock.widgets.host`，与监督者、宿主侧连接同一个分类。
 * - 成功路径（每帧都会走）只打 debug：协议层不该在正常运行里刷日志。
 *
 * @warning 本类只发信号、不杀进程：`protocolViolation()` / `heartbeatLost()` 之后连接即作废，
 *          由监督者统一断开并结束宿主。
 */
#include <QJsonArray>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QTimer>
#include <QtGlobal>
#include <limits>

#include "widgets/host/HostProtocolChannel.hpp"

Q_LOGGING_CATEGORY(lcHostChannel, "mydock.widgets.host")

namespace my_dock::widgets
{
namespace
{
/**
 * @brief 只保留数组里的字符串项。
 * @param value JSON 值。
 * @return 字符串列表；不是数组时为空。
 */
QStringList stringListFromJson(const QJsonValue& value)
{
    QStringList result;
    if (!value.isArray())
    {
        return result;
    }
    const QJsonArray array = value.toArray();
    for (const auto& entry : array)
    {
        if (entry.isString())
        {
            result.append(entry.toString());
        }
    }
    return result;
}

/**
 * @brief 读一个整数字段。
 * @param object 源对象。
 * @param key 键名。
 * @param fallback 缺失或类型不符时的默认值。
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

HostProtocolChannel::HostProtocolChannel(const Options& options, QObject* parent)
    : QObject(parent), m_options(options)
{
    m_pingTimer = new QTimer(this);
    connect(m_pingTimer, &QTimer::timeout, this, &HostProtocolChannel::sendPing);

    m_pingTimeoutTimer = new QTimer(this);
    m_pingTimeoutTimer->setSingleShot(true);
    connect(m_pingTimeoutTimer, &QTimer::timeout, this, &HostProtocolChannel::onPingTimeout);
}

HostProtocolChannel::~HostProtocolChannel()
{
    detach();
}

void HostProtocolChannel::attach(QLocalSocket* socket, const QString& expectedToken)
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
    connect(m_socket, &QLocalSocket::readyRead, this, &HostProtocolChannel::onReadyRead);
    connect(m_socket, &QLocalSocket::disconnected, this,
            [this]()
            {
                qCInfo(lcHostChannel) << "widget pipe disconnected";
                emit disconnected();
            });
}

void HostProtocolChannel::detach()
{
    stopHeartbeat();
    m_ready = false;
    m_receiveBuffer.clear();
    m_pendingPingId = 0;
    m_consecutivePingTimeouts = 0;

    // 待响应请求的定时器随表一起释放；不发 requestFailed（调用方决定要不要上报）
    for (const HostPendingCall& call : m_pending)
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

bool HostProtocolChannel::isReady() const
{
    return m_ready;
}

bool HostProtocolChannel::hasConnection() const
{
    return m_socket != nullptr;
}

void HostProtocolChannel::startHeartbeat()
{
    if (m_socket == nullptr)
    {
        return;
    }
    m_consecutivePingTimeouts = 0;
    m_pingTimer->start(m_options.pingIntervalMs);
}

void HostProtocolChannel::stopHeartbeat()
{
    m_pingTimer->stop();
    m_pingTimeoutTimer->stop();
    m_pendingPingId = 0;
    m_consecutivePingTimeouts = 0;
}

qint32 HostProtocolChannel::nextRequestId()
{
    const qint32 current = m_nextRequestId;
    m_nextRequestId =
        (m_nextRequestId == std::numeric_limits<qint32>::max()) ? 1 : (m_nextRequestId + 1);
    return current;
}

bool HostProtocolChannel::writeMessage(const Message& message)
{
    if (m_socket == nullptr || m_socket->state() != QLocalSocket::ConnectedState)
    {
        return false;
    }
    const QByteArray frame = WidgetCodec::encode(message);
    return m_socket->write(frame) == frame.size();
}

bool HostProtocolChannel::sendRequest(WidgetMethod method, const QJsonObject& params,
                                      bool withTimeout, qint32* id)
{
    const QString name = methodName(method);
    if (!m_ready || m_socket == nullptr)
    {
        emit requestFailed(method, QStringLiteral("not_ready"), QStringLiteral("小部件宿主未运行"));
        return false;
    }

    const qint32 requestId = nextRequestId();
    HostPendingCall call;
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

    if (!writeMessage(WidgetCodec::request(method, requestId, params)))
    {
        HostPendingCall discarded;
        takePendingCall(requestId, &discarded);
        emit requestFailed(method, QStringLiteral("io"), QStringLiteral("写入管道失败"));
        emit protocolViolation(QStringLiteral("写入管道失败：%1").arg(name));
        return false;
    }
    if (id != nullptr)
    {
        *id = requestId;
    }
    return true;
}

void HostProtocolChannel::failAllPending(const QString& reason)
{
    const QList<qint32> ids = m_pending.keys();
    for (const qint32 id : ids)
    {
        HostPendingCall call;
        if (!takePendingCall(id, &call))
        {
            continue;
        }
        if (call.method == WidgetMethod::HostShutdown)
        {
            // 正常关闭时这条请求本来就不会有结果，不该报成失败
            continue;
        }
        emit requestFailed(call.method, QStringLiteral("disconnected"), reason);
    }
}

bool HostProtocolChannel::takePendingCall(qint32 id, HostPendingCall* call)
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

void HostProtocolChannel::onRequestTimeout(qint32 id)
{
    HostPendingCall call;
    if (!takePendingCall(id, &call))
    {
        return;
    }
    const QString name = methodName(call.method);
    qCWarning(lcHostChannel) << "request timed out:" << name;
    emit requestFailed(call.method, QStringLiteral("timeout"),
                       QStringLiteral("小部件宿主没有响应（超时）"));
    // 契约 §4：请求超时说明宿主可能卡死，按协议错误处理（由监督者结束并重启）
    emit protocolViolation(QStringLiteral("请求超时：%1").arg(name));
}

void HostProtocolChannel::onReadyRead()
{
    if (m_socket == nullptr)
    {
        return;
    }
    m_receiveBuffer.append(m_socket->readAll());
    while (!m_receiveBuffer.isEmpty() && m_socket != nullptr)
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
            emit protocolViolation(
                QStringLiteral("协议帧不合法（decode 返回 %1）").arg(static_cast<qint32>(result)));
            return;
        }
        handleMessage(message);
    }
}

void HostProtocolChannel::handleMessage(const Message& message)
{
    switch (message.type)
    {
        case MessageType::Request:
            if (m_ready)
            {
                // 握手完成后宿主只允许发事件与响应，请求一律视为协议错误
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

void HostProtocolChannel::handleHello(const Message& message)
{
    WidgetMethod method = WidgetMethod::HostHello;
    if (!parseMethod(message.method, &method) || method != WidgetMethod::HostHello)
    {
        emit protocolViolation(QStringLiteral("第一帧不是 host.hello：%1").arg(message.method));
        return;
    }

    const QJsonObject params = message.params;
    const qint32 protocol = intFromObject(params, QStringLiteral("protocol"), -1);
    if (protocol != kProtocolVersion)
    {
        emit protocolViolation(QStringLiteral("协议版本不匹配（宿主 %1，dock %2）")
                                   .arg(protocol)
                                   .arg(kProtocolVersion));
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
    if (!writeMessage(WidgetCodec::response(message.id, result)))
    {
        emit protocolViolation(QStringLiteral("无法写入握手响应"));
        return;
    }

    m_ready = true;
    const qint32 hostPid = intFromObject(params, QStringLiteral("pid"), 0);
    const QStringList widgetTypes = stringListFromJson(params.value(QStringLiteral("widgetTypes")));
    qCInfo(lcHostChannel) << "handshake accepted, host pid" << hostPid << "types" << widgetTypes;
    emit handshakeSucceeded(hostPid, widgetTypes);
}

void HostProtocolChannel::handleResponse(const Message& message)
{
    // 心跳响应：不走通用请求表，单独复位连续超时计数
    if (m_pendingPingId != 0 && message.id == m_pendingPingId)
    {
        m_pendingPingId = 0;
        m_pingTimeoutTimer->stop();
        m_consecutivePingTimeouts = 0;
        return;
    }

    HostPendingCall call;
    if (!takePendingCall(message.id, &call))
    {
        // 迟到的响应（请求已超时、宿主随后才回）只记日志，不因此断开
        qCWarning(lcHostChannel) << "ignoring response for unknown id" << message.id;
        return;
    }

    if (!message.ok)
    {
        emit requestFailed(call.method, errorCodeName(message.errorCode), message.errorMessage);
        return;
    }
    emit responseReceived(call.method, call.params, message.result);
}

void HostProtocolChannel::handleEvent(const Message& message)
{
    WidgetMethod method = WidgetMethod::HostError;
    if (!parseMethod(message.method, &method))
    {
        // 不认识的事件只记日志：事件没有响应通道，为它断开得不偿失
        qCWarning(lcHostChannel) << "ignoring unknown event:" << message.method;
        return;
    }
    if (isDockToHost(method))
    {
        emit protocolViolation(
            QStringLiteral("宿主发来 dock→宿主方向的事件：%1").arg(methodName(method)));
        return;
    }
    emit eventReceived(method, message.params);
}

void HostProtocolChannel::sendPing()
{
    if (!m_ready || m_socket == nullptr)
    {
        return;
    }
    m_pendingPingId = nextRequestId();
    if (!writeMessage(WidgetCodec::request(WidgetMethod::HostPing, m_pendingPingId)))
    {
        emit protocolViolation(QStringLiteral("心跳写入失败"));
        return;
    }
    m_pingTimeoutTimer->start(m_options.pingTimeoutMs);
}

void HostProtocolChannel::onPingTimeout()
{
    m_consecutivePingTimeouts += 1;
    qCWarning(lcHostChannel) << "heartbeat timeout" << m_consecutivePingTimeouts << "of"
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
}  // namespace my_dock::widgets
