/**
 * @file   ChildConnection.hpp
 * @brief  子进程侧的管道连接：令牌读取、握手、分帧读写、按方法名分发请求与父进程监视。
 *
 * @details
 * 契约 docs/ipc.md 在子进程侧的落地：
 * - **连接**：`QLocalSocket` 连父进程监听的管道，第一帧发 `Options::helloMethod` 请求
 *   （`protocol` / `token` / `pid` 加上调用方提供的 `helloParams`），等父进程回 `ok:true`；
 *   握手超时、版本不符、被拒都经 `exitRequested()` 上报；
 * - **令牌**：从 `Options::tokenEnvironmentVariable` 读出后**立即 `qunsetenv()`**，
 *   孙进程与后续读取者都拿不到它；
 * - **分帧**：`FrameCodec` 编解码；`decode()` 返回任何非 `Ok` 都断开退出（不做重同步）；
 * - **分发**：`pingMethod` 回空响应、`shutdownMethod` 先调注入的落盘回调再回响应并退出，
 *   这两个方法按方法名优先处理，不需要登记进 `inboundMethods`；其余 `inboundMethods` 里的
 *   方法交给注入的 `RequestHandler`；不认识的方法回 `unknown_method`，`outboundMethods` 里的
 *   方法被当作请求发来按协议错误退出；
 * - **孤儿防护**：管道断开立即退出；另持有父进程句柄（`OpenProcess(SYNCHRONIZE)`）
 *   配 `QWinEventNotifier`，父进程结束时自己也退出。
 *
 * @note
 * - 连接层不认识任何业务类型：业务语义全部经 `RequestHandler` 注入，可脱离业务单测。
 * - 全部方法只在 GUI 线程调用；写操作不阻塞（`QLocalSocket::write` 只是入队）。
 * - 只依赖 QtCore + QtNetwork。
 *
 * @warning 连接层不缓存请求状态：握手请求之外，子进程只发事件、不发请求。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>
#include <functional>

#include "ipc/FrameCodec.hpp"
#include "ipc/IpcMessage.hpp"

class QLocalSocket;
class QTimer;
class QWinEventNotifier;

namespace my_dock::ipc
{
/**
 * @brief 一次请求的处理结果（子进程侧）。
 *
 * @note 用值语义的结构而不是异常：业务代码不抛异常（见 docs/cpp-typle.md 第十章）。
 */
struct Reply
{
    bool ok{false};                 ///< 成功为 true
    QJsonValue result;              ///< 成功时的结果
    QString code{errorInternal()};  ///< 失败时的线上错误码
    QString message;                ///< 失败时的可读说明（只进日志）
};

/// 请求处理器：由业务层注入，负责除心跳与关闭之外的方法语义。
using RequestHandler = std::function<Reply(const QString& method, const QJsonObject& params)>;

/**
 * @brief 子进程与父进程之间的唯一连接。
 *
 * @details 生命周期：`start()` → 连上并发握手请求 → `ready()` → 收请求 / 发事件 →
 * 任一方断开或以任何理由失败 → `exitRequested()`，子进程主函数据此结束事件循环。
 */
class ChildConnection final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 连接参数。
     */
    struct Options
    {
        QString pipeName;                  ///< 管道名（调用方按会话规则计算）
        QString token;                     ///< 令牌；空表示读环境变量并删除
        QString tokenEnvironmentVariable;  ///< 承载令牌的环境变量名
        FrameCodec::Options codec;         ///< 帧编解码参数（含协议版本）
        QString helloMethod;               ///< 握手方法名（子进程 → 父进程请求）
        QString pingMethod;                ///< 心跳方法名（父进程 → 子进程请求）
        QString shutdownMethod;            ///< 正常关闭方法名（父进程 → 子进程请求）
        QStringList inboundMethods;        ///< 父进程 → 子进程方向的业务方法（心跳与关闭不必登记）
        QStringList outboundMethods;       ///< 子进程 → 父进程方向的全部方法（握手与事件）
        QJsonObject helloParams;  ///< 握手的业务参数；`protocol` / `token` / `pid` 由本类填写
        qint32 handshakeTimeoutMs{kDefaultHandshakeTimeoutMs};  ///< 握手超时
        qint64 parentProcessId{0};                              ///< 父进程 id；0 表示自动探测父进程
        bool watchParentProcess{true};                          ///< 是否监视父进程，防止成为孤儿
    };

    /**
     * @brief 用显式参数构造。
     * @param options 连接参数，按值保存。
     * @param parent 可选的 QObject 父对象。
     */
    explicit ChildConnection(const Options& options, QObject* parent = nullptr);

    ~ChildConnection() override;

    Q_DISABLE_COPY(ChildConnection)

    /**
     * @brief 注入请求处理器。
     * @param handler 处理器；传空函数对象表示拒绝所有业务请求（回 `unknown_method`）。
     */
    void setRequestHandler(RequestHandler handler);

    /**
     * @brief 注入「退出前落盘」回调（收到 `shutdownMethod` 时调用）。
     * @param handler 回调；应当幂等，失败要自己记日志。
     */
    void setShutdownHandler(std::function<void()> handler);

    /**
     * @brief 开始连接：读令牌（并立刻删除）、连管道、发握手请求。
     * @param error 可选错误输出；只在**同步**失败（没有令牌、重复 `start()`）时写入原因。
     * @return 已发起连接返回 true；没有令牌或本连接已启动 / 正在退出返回 false。
     * @note 后续失败（连不上、握手被拒、协议错误、管道断开）一律经 `exitRequested()` 上报。
     *       重复调用不会重新连一次：那会覆盖父进程句柄与通知器，留下泄漏的句柄。
     */
    bool start(QString* error = nullptr);

    /// @brief 是否已通过握手。
    bool isReady() const;

    /// @brief 实际使用的管道名。
    QString pipeName() const;

    /// @brief 连接参数。
    const Options& options() const;

    /**
     * @brief 推一条事件给父进程。
     * @param method 事件方法名（不得是父进程 → 子进程方向）。
     * @param params 事件参数。
     * @return 已写入返回 true；未握手、方向错误或写失败返回 false（已记日志）。
     */
    bool sendEvent(const QString& method, const QJsonObject& params = {});

signals:
    /// @brief 握手完成，可以收发命令。
    void ready();

    /**
     * @brief 需要结束子进程。
     * @param exitCode 建议的退出码（0 正常关闭，1 协议或连接失败）。
     * @param reason 可读原因，已写日志。
     * @note 一个连接只会发一次：发出后其他收发都会被忽略。
     */
    void exitRequested(qint32 exitCode, QString reason);

private:
    /**
     * @brief 把一条消息编码并写入管道。
     * @param message 待发送消息。
     * @return 已整帧写出返回 true；写不完整时按致命错误 `requestExit()` 并返回 false。
     */
    bool writeMessage(const Message& message);

    /// @brief 连接建立后的第一件事：发握手请求并启动握手超时。
    void sendHello();

    /// @brief 读套接字并逐帧解码；解码失败立即退出。
    void onSocketReadyRead();

    /**
     * @brief 分发一条已解出的消息。
     * @param message 消息。
     */
    void handleMessage(const Message& message);

    /**
     * @brief 处理父进程发来的请求。
     * @param message 请求消息。
     */
    void handleRequest(const Message& message);

    /**
     * @brief 处理父进程发来的响应（只可能是握手请求的响应）。
     * @param message 响应消息。
     */
    void handleResponse(const Message& message);

    /**
     * @brief 结束子进程：发信号、断开连接（只生效一次）。
     * @param exitCode 建议退出码。
     * @param reason 可读原因。
     */
    void requestExit(qint32 exitCode, const QString& reason);

    /**
     * @brief 打开父进程句柄并挂上退出通知。
     * @param processId 父进程 id；0 表示先探测父进程。
     * @return 已挂上返回 true；探测或打开失败返回 false（只记 warning，不影响连通性）。
     */
    bool watchParent(qint64 processId);

    /**
     * @brief 释放父进程句柄与通知器。
     * @note 必须先销毁通知器再 `CloseHandle`：`QWinEventNotifier` 的注销依赖句柄有效。
     */
    void releaseParentWatch();

    Options m_options;                            ///< 连接参数
    FrameCodec m_codec;                           ///< 帧编解码器
    QLocalSocket* m_socket{nullptr};              ///< 与父进程的连接
    QTimer* m_handshakeTimer{nullptr};            ///< 握手超时
    QWinEventNotifier* m_parentWatcher{nullptr};  ///< 父进程退出通知（仅 Windows）
    void* m_parentHandle{nullptr};                ///< `OpenProcess(SYNCHRONIZE)` 的句柄
    QByteArray m_receiveBuffer;                   ///< 接收缓冲（可能含半帧）
    RequestHandler m_requestHandler;              ///< 请求处理器
    std::function<void()> m_shutdownHandler;      ///< 退出前落盘回调
    QString m_token;                              ///< 令牌（读后即从环境删除）
    qint32 m_handshakeRequestId{0};               ///< 握手请求的 id
    bool m_ready{false};                          ///< 是否已握手
    bool m_exitSent{false};                       ///< 是否已发出退出请求
};

/**
 * @brief 探测当前进程的父进程 id。
 * @return 父进程 id；探测失败返回 0。
 * @note 子进程由父进程用 `QProcess` 拉起，因此不需要额外传参；用 Toolhelp 快照而不是
 *       `NtQueryInformationProcess`，避免依赖未文档化接口。
 */
qint64 parentProcessId();
}  // namespace my_dock::ipc
