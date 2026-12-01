/**
 * @file   ProtocolChannel.hpp
 * @brief  父进程侧的协议通道：分帧、握手校验、请求/响应表、事件分发与心跳。
 *
 * @details
 * 契约 docs/ipc.md 里「与字节流打交道」的那一半集中在本类，进程与重启策略在
 * `ProcessSupervisor`：
 * - **分帧**：`FrameCodec` 解码，`NeedMoreData` 等下一次 `readyRead`，任何其他结果都是
 *   协议错误（立即断开，不重同步）；
 * - **握手**：连上后第一帧必须是 `Options::helloMethod` 请求，`protocol` 与 `token` 都要
 *   对得上，否则报协议错误；握手完成前的其他帧、以及子进程发来的请求同样按协议错误处理；
 * - **请求表**：自增 id + 每条请求一个超时定时器；超时既发 `requestFailed()`，也上报
 *   协议错误（子进程可能卡死，由监督者结束它并计入崩溃）；
 * - **心跳**：`pingIntervalMs` 发一次 `pingMethod`，`pingTimeoutMs` 内没响应记一次超时，
 *   连续 `maxPingTimeouts` 次就发 `heartbeatLost()`；
 * - **事件**：只接受 `inboundEvents` 里的方法；`outboundMethods` 里的方法被当作事件发来
 *   按协议错误处理，其余不认识的事件只记日志。
 *
 * @note
 * - 本类不碰 `QProcess`、不杀进程、不做退避重启：所有「致命」情况只发信号，由监督者
 *   统一收尾，保证一次失败只被处理一次。
 * - 通道持有套接字（`attach()` 时 `setParent(this)`），`detach()` 会断开信号、`abort()` 并
 *   `deleteLater()`；监督者不要在通道之外再操作套接字。
 * - 全部方法只在 GUI 线程调用；只依赖 QtCore + QtNetwork。
 *
 * @warning 协议错误之后不要继续写帧：`protocolViolation()` 发出即代表这条连接作废。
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

#include "ipc/FrameCodec.hpp"
#include "ipc/IpcMessage.hpp"

class QLocalSocket;
class QTimer;

namespace my_dock::ipc
{
/// 请求响应超时（毫秒）：这么久没有响应记一次超时并结束子进程。
inline constexpr qint32 kDefaultRequestTimeoutMs = 5000;

/// 心跳间隔（毫秒）。
inline constexpr qint32 kDefaultPingIntervalMs = 5000;

/// 心跳响应超时（毫秒）：超时未收到响应记一次超时。
inline constexpr qint32 kDefaultPingTimeoutMs = 3000;

/// 连续心跳超时次数：达到即结束子进程并计入崩溃次数。
inline constexpr qint32 kDefaultMaxPingTimeouts = 3;

/**
 * @brief 一条已发出、等待响应的请求。
 */
struct PendingCall
{
    QString method;          ///< 请求方法（线上原文），用于响应分发
    QJsonObject params;      ///< 请求参数（业务层回读用）
    QTimer* timer{nullptr};  ///< 超时定时器；心跳不走这张表
};

/**
 * @brief 一条子进程连接的协议通道。
 *
 * @details 生命周期：`attach(socket)` → `handshakeSucceeded()` → 收发 → `detach()`。
 * 握手失败、协议错误、心跳丢失与请求超时都只发信号，通道自身不结束进程。
 */
class ProtocolChannel final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 通道参数。
     *
     * @note 令牌不在参数里：它每次拉起子进程都会换，随 `attach()` 一起传，避免出现
     *       「通道还记着上次的令牌」这种只在重启时才暴露的错位。
     */
    struct Options
    {
        FrameCodec::Options codec;    ///< 帧编解码参数（含协议版本）
        QString helloMethod;          ///< 握手方法名（子进程 → 父进程请求）
        QString pingMethod;           ///< 心跳方法名（父进程 → 子进程请求）
        QString shutdownMethod;       ///< 正常关闭方法名（失败时不上报）
        QStringList inboundEvents;    ///< 子进程允许发来的事件方法
        QStringList outboundMethods;  ///< 父进程 → 子进程方向的方法
        QString notReadyMessage;      ///< 未就绪时 `requestFailed` 的说明
        QString timeoutMessage;       ///< 请求超时时 `requestFailed` 的说明
        /// 协议错误原因里对子进程的称呼（原因会随失败请求透传给业务层）
        QString peerLabel{QStringLiteral("子进程")};
        /// 协议错误原因里对本进程的称呼
        QString selfLabel{QStringLiteral("父进程")};
        qint32 requestTimeoutMs{kDefaultRequestTimeoutMs};  ///< 请求响应超时
        qint32 pingIntervalMs{kDefaultPingIntervalMs};      ///< 心跳间隔
        qint32 pingTimeoutMs{kDefaultPingTimeoutMs};        ///< 单次心跳超时
        qint32 maxPingTimeouts{kDefaultMaxPingTimeouts};    ///< 连续心跳超时上限
    };

    /**
     * @brief 构造通道。
     * @param options 通道参数，按值保存。
     * @param parent 可选的 QObject 父对象。
     */
    explicit ProtocolChannel(const Options& options, QObject* parent = nullptr);

    /// @brief 析构：`detach()` 停心跳、中止并释放连接、丢弃待响应请求（不发信号）。
    ~ProtocolChannel() override;

    Q_DISABLE_COPY(ProtocolChannel)

    /**
     * @brief 接管一条已建立的连接。
     * @param socket 由 `QLocalServer::nextPendingConnection()` 交出的连接；所有权转给本通道。
     * @param expectedToken 本次拉起子进程时写入环境变量的令牌，握手时逐字比对。
     * @note 重复调用会先 `detach()` 旧连接；缓冲区与握手状态回到初始值。
     */
    void attach(QLocalSocket* socket, const QString& expectedToken);

    /**
     * @brief 断开并释放当前连接（停止心跳、清空待响应请求，不发信号）。
     * @note 顺序是硬契约：**先** `failAllPending()`、**后** `detach()`。`detach()` 直接清空
     *       待响应表，反过来调用时在途请求不会收到 `requestFailed()`，业务层的命令会静默消失。
     */
    void detach();

    /// @brief 当前是否已通过握手。
    bool isReady() const;

    /// @brief 当前是否持有连接。
    bool hasConnection() const;

    /**
     * @brief 发一条请求。
     * @param method 方法名（必须是父进程 → 子进程方向）。
     * @param params 参数。
     * @param withTimeout true 表示挂 `requestTimeoutMs` 的超时定时器。
     * @param id 成功发出时写入自增 id，允许为 nullptr。
     * @return 已写出返回 true；未握手或写失败返回 false（已发 `requestFailed()`）。
     */
    bool sendRequest(const QString& method, const QJsonObject& params, bool withTimeout,
                     qint32* id);

    /**
     * @brief 让所有待响应请求以失败收场（子进程退出、连接断开时调用）。
     * @param reason 可读原因，写进 `requestFailed()` 的说明。
     * @note `shutdownMethod` 那条不发失败：正常关闭时它本来就不会有结果。
     */
    void failAllPending(const QString& reason);

    /// @brief 启动心跳（握手成功后由监督者调用）。
    void startHeartbeat();

    /// @brief 停止心跳（断开或关闭前调用）。
    void stopHeartbeat();

signals:
    /**
     * @brief 握手通过，可以收发命令。
     * @param peerPid 子进程在握手参数里上报的 pid。
     * @param helloParams 握手请求的参数，已去掉传输专用的 `token`（业务字段由调用方自己读）。
     */
    void handshakeSucceeded(qint32 peerPid, QJsonObject helloParams);

    /**
     * @brief 协议错误：调用方必须断开并结束子进程。
     * @param reason 可读原因（含坏帧原因、请求超时、反方向帧等）。
     */
    void protocolViolation(QString reason);

    /**
     * @brief 连续心跳超时达到上限。
     * @param consecutiveTimeouts 连续超时次数。
     * @note 通道已经停掉心跳；调用方负责结束子进程并计入崩溃。
     */
    void heartbeatLost(qint32 consecutiveTimeouts);

    /**
     * @brief 某条请求失败。
     * @param method 请求方法名。
     * @param errorCode 错误码：对端回的错误码，或本地失败原因
     *        （`errorTimeout()` / `errorNotReady()` / `errorIo()` / `errorDisconnected()`）。
     * @param message 可读说明。
     */
    void requestFailed(QString method, QString errorCode, QString message);

    /**
     * @brief 收到成功响应。
     * @param method 对应请求的方法名。
     * @param requestParams 原请求的参数。
     * @param result 响应结果。
     */
    void responseReceived(QString method, QJsonObject requestParams, QJsonValue result);

    /**
     * @brief 收到子进程事件。
     * @param method 事件方法名（一定在 `inboundEvents` 里）。
     * @param params 事件参数。
     */
    void eventReceived(QString method, QJsonObject params);

    /// @brief 连接已断开（子进程关闭、被结束或管道出错）。
    void disconnected();

private:
    /// @brief 读套接字并逐帧解码。
    void onReadyRead();

    /**
     * @brief 按握手阶段分发一条消息。
     * @param message 已解出的消息。
     */
    void handleMessage(const Message& message);

    /**
     * @brief 校验并完成握手。
     * @param message 握手请求。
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

    /// @brief 发一次心跳并启动单次超时计时。
    void sendPing();

    /// @brief 心跳超时：累加连续次数，达到上限发 `heartbeatLost()`。
    void onPingTimeout();

    /**
     * @brief 取走一条待响应请求（停止并释放它的超时定时器）。
     * @param id 请求 id。
     * @param call 成功时写入该条记录，允许为 nullptr。
     * @return 有这条记录返回 true。
     */
    bool takePendingCall(qint32 id, PendingCall* call);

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

    Options m_options;                     ///< 通道参数
    FrameCodec m_codec;                    ///< 帧编解码器
    QString m_expectedToken;               ///< 本次连接允许的令牌
    QLocalSocket* m_socket{nullptr};       ///< 当前连接；本对象的子对象
    QTimer* m_pingTimer{nullptr};          ///< 心跳周期
    QTimer* m_pingTimeoutTimer{nullptr};   ///< 单次心跳超时
    QByteArray m_receiveBuffer;            ///< 接收缓冲（可能含半帧）
    QHash<qint32, PendingCall> m_pending;  ///< id → 待响应请求
    qint32 m_nextRequestId{1};             ///< 请求 id 自增
    qint32 m_pendingPingId{0};             ///< 正在等响应的心跳 id，0 表示无
    qint32 m_consecutivePingTimeouts{0};   ///< 连续心跳超时次数
    bool m_ready{false};                   ///< 是否已通过握手
};
}  // namespace my_dock::ipc
