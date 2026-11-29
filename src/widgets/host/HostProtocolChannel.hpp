/**
 * @file   HostProtocolChannel.hpp
 * @brief  dock 侧的协议通道：分帧、握手校验、请求/响应表、事件分发与心跳。
 *
 * @details
 * 契约 [docs/widget-host.md] §2、§3、§4 里「与字节流打交道」的那一半集中在本文里，
 * `HostSupervisor` 只负责进程与策略：
 * - **分帧**：`WidgetCodec` 解码，`NeedMoreData` 等下一次 `readyRead`，任何其他结果都是
 *   协议错误（契约 §3 的「立即断开」，不重同步）；
 * - **握手**：连上后第一帧必须是 `host.hello`，`protocol` 与 `token` 都要对得上，否则报协议
 *   错误；握手完成前的其他帧、以及宿主的反方向请求同样按协议错误处理；
 * - **请求表**：自增 id + 每条请求一个超时定时器；超时既发 `requestFailed()`，也上报
 *   协议错误（宿主可能卡死，由监督者结束它并计入崩溃）；
 * - **心跳**：`pingIntervalMs` 发一次 `host.ping`，`pingTimeoutMs` 内没响应记一次超时，
 *   连续 `maxPingTimeouts` 次就发 `heartbeatLost()`；
 * - **事件**：`widget.changed` / `widget.quarantined` / `host.error` 原样解出参数交给上层，
 *   本类不认识 `WidgetInstance`。
 *
 * @note
 * - 本类不碰 `QProcess`、不杀进程、不做退避重启：所有「致命」情况只发信号，由监督者
 *   统一收尾，保证一次失败只被处理一次。
 * - 通道持有套接字（`attach()` 时 `setParent(this)`），`detach()` 会断开信号、`abort()` 并
 *   `deleteLater()`；监督者不要在通道之外再操作套接字。
 * - 全部方法只在 GUI 线程调用。
 *
 * @warning 协议错误之后不要继续写帧：`protocolViolation()` 发出即代表这条连接作废，
 *          监督者会 `kill()` 宿主，连接上的任何后续字节都没有意义。
 */

#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "widgets/host/WidgetProtocol.hpp"

class QLocalSocket;
class QTimer;

namespace my_dock::widgets
{
/// 请求响应超时（毫秒）：这么久没有响应记一次超时并结束宿主（契约 §4 的卡死兜底）。
/// @note 定义在协议通道里：它是「一条请求能等多久」的唯一权威，监督者的 `Options` 只是转手。
inline constexpr qint32 kHostRequestTimeoutMs = 5000;

/**
 * @brief 一条已发出、等待响应的请求。
 */
struct HostPendingCall
{
    WidgetMethod method{WidgetMethod::HostPing};  ///< 请求方法，用于响应分发
    QJsonObject params;                           ///< 请求参数（`widget.add` 要回读类型）
    QTimer* timer{nullptr};                       ///< 超时定时器；心跳不走这张表
};

/**
 * @brief 一条宿主连接的协议通道。
 *
 * @details 生命周期：`attach(socket)` → `handshakeSucceeded()` → 收发 → `detach()`。
 * 握手失败、协议错误、心跳丢失与请求超时都只发信号，通道自身不结束进程。
 */
class HostProtocolChannel final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 通道参数。
     *
     * @note 令牌不在参数里：它每次拉起宿主都会换，随 `attach()` 一起传，避免出现
     *       「通道还记着上次的令牌」这种只在重启时才暴露的错位。
     */
    struct Options
    {
        qint32 requestTimeoutMs{kHostRequestTimeoutMs};  ///< 请求响应超时
        qint32 pingIntervalMs{kPingIntervalMs};          ///< 心跳间隔
        qint32 pingTimeoutMs{kPingTimeoutMs};            ///< 单次心跳超时
        qint32 maxPingTimeouts{kMaxPingTimeouts};        ///< 连续心跳超时上限
    };

    /**
     * @brief 构造通道。
     * @param options 通道参数，按值保存。
     * @param parent 可选的 QObject 父对象。
     */
    explicit HostProtocolChannel(const Options& options, QObject* parent = nullptr);

    ~HostProtocolChannel() override;

    Q_DISABLE_COPY(HostProtocolChannel)

    /**
     * @brief 接管一条已建立的连接。
     * @param socket 由 `QLocalServer::nextPendingConnection()` 交出的连接；所有权转给本通道。
     * @param expectedToken 本次拉起宿主时写入 `MYDOCK_WIDGET_TOKEN` 的令牌，握手时逐字比对。
     * @note 重复调用会先 `detach()` 旧连接；缓冲区与握手状态回到初始值。
     */
    void attach(QLocalSocket* socket, const QString& expectedToken);

    /// @brief 断开并释放当前连接（停止心跳、清空待响应请求，不发信号）。
    void detach();

    /// @brief 当前是否已通过 `host.hello`。
    bool isReady() const;

    /// @brief 当前是否持有连接。
    bool hasConnection() const;

    /**
     * @brief 发一条请求。
     * @param method 方法（必须是 dock → 宿主方向）。
     * @param params 参数。
     * @param withTimeout true 表示挂 `requestTimeoutMs` 的超时定时器。
     * @param id 成功发出时写入自增 id。
     * @return 已写出返回 true；未握手或写失败返回 false（已发 `requestFailed()`）。
     */
    bool sendRequest(WidgetMethod method, const QJsonObject& params, bool withTimeout, qint32* id);

    /**
     * @brief 让所有待响应请求以失败收场（宿主退出、连接断开、手动重启时调用）。
     * @param reason 可读原因，写进 `requestFailed()` 的说明。
     * @note `host.shutdown` 那条不发失败：正常关闭时它本来就不会有结果。
     */
    void failAllPending(const QString& reason);

    /// @brief 启动心跳（握手成功后由监督者调用）。
    void startHeartbeat();

    /// @brief 停止心跳（断开或关闭前调用）。
    void stopHeartbeat();

signals:
    /**
     * @brief 握手通过，可以收发命令。
     * @param hostPid 宿主在 `host.hello` 里上报的 pid。
     * @param widgetTypes 宿主声明支持的实例类型名。
     */
    void handshakeSucceeded(qint32 hostPid, QStringList widgetTypes);

    /**
     * @brief 协议错误：调用方必须断开并结束宿主。
     * @param reason 可读原因（含坏帧原因、请求超时、反方向帧等）。
     */
    void protocolViolation(QString reason);

    /**
     * @brief 连续心跳超时达到上限。
     * @param consecutiveTimeouts 连续超时次数。
     * @note 通道已经停掉心跳；调用方负责结束宿主并计入崩溃。
     */
    void heartbeatLost(qint32 consecutiveTimeouts);

    /**
     * @brief 某条请求失败。
     * @param method 请求方法。
     * @param errorCode 错误码：协议错误码（`unknown_type` 等）、`timeout`、`not_ready`、
     *                  `io` 或 `disconnected`。
     * @param message 可读说明，可直接展示给用户。
     */
    void requestFailed(WidgetMethod method, QString errorCode, QString message);

    /**
     * @brief 收到成功响应。
     * @param method 对应请求的方法。
     * @param requestParams 原请求的参数（`widget.add` 要回读 type、`widget.configure` 要回读
     *                      instanceId）。
     * @param result 响应结果。
     */
    void responseReceived(WidgetMethod method, QJsonObject requestParams, QJsonValue result);

    /**
     * @brief 收到宿主事件。
     * @param method 事件方法（`widget.changed` / `widget.quarantined` / `host.error`）。
     * @param params 事件参数。
     */
    void eventReceived(WidgetMethod method, QJsonObject params);

    /// @brief 连接已断开（宿主关闭、被结束或管道出错）。
    void disconnected();

private:
    /**
     * @brief 读套接字并逐帧解码。
     */
    void onReadyRead();

    /**
     * @brief 按握手阶段分发一条消息。
     * @param message 已解出的消息。
     */
    void handleMessage(const Message& message);

    /**
     * @brief 校验并完成握手。
     * @param message `host.hello` 请求。
     */
    void handleHello(const Message& message);

    /**
     * @brief 处理响应：心跳复位、成功分发、失败上报。
     * @param message 响应消息。
     */
    void handleResponse(const Message& message);

    /**
     * @brief 处理事件：方向校验后交给上层。
     * @param message 事件消息。
     */
    void handleEvent(const Message& message);

    /**
     * @brief 发一次心跳并启动单次超时计时。
     */
    void sendPing();

    /**
     * @brief 心跳超时：累加连续次数，达到上限发 `heartbeatLost()`。
     */
    void onPingTimeout();

    /**
     * @brief 取走一条待响应请求（停止并释放它的超时定时器）。
     * @param id 请求 id。
     * @param call 成功时写入该条记录。
     * @return 有这条记录返回 true。
     */
    bool takePendingCall(qint32 id, HostPendingCall* call);

    /**
     * @brief 请求超时：发 `requestFailed()` 与 `protocolViolation()`。
     * @param id 请求 id。
     */
    void onRequestTimeout(qint32 id);

    /**
     * @brief 取下一个请求 id。
     * @return 自增正整数；到达 `qint32` 上限后回绕到 1（0 永远不用）。
     */
    qint32 nextRequestId();

    /**
     * @brief 整帧写出一条消息。
     * @param message 消息。
     * @return 已整帧写出返回 true。
     */
    bool writeMessage(const Message& message);

    Options m_options;                         ///< 通道参数
    QString m_expectedToken;                   ///< 本次连接允许的令牌
    QLocalSocket* m_socket{nullptr};           ///< 当前连接；本对象的子对象
    QTimer* m_pingTimer{nullptr};              ///< 心跳周期
    QTimer* m_pingTimeoutTimer{nullptr};       ///< 单次心跳超时
    QByteArray m_receiveBuffer;                ///< 接收缓冲（可能含半帧）
    QHash<qint32, HostPendingCall> m_pending;  ///< id → 待响应请求
    qint32 m_nextRequestId{1};                 ///< 请求 id 自增
    qint32 m_pendingPingId{0};                 ///< 正在等响应的心跳 id，0 表示无
    qint32 m_consecutivePingTimeouts{0};       ///< 连续心跳超时次数
    bool m_ready{false};                       ///< 是否已通过 `host.hello`
};
}  // namespace my_dock::widgets
