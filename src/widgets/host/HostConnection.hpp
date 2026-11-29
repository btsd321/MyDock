/**
 * @file   HostConnection.hpp
 * @brief  宿主侧的管道连接与请求分发：令牌握手、分帧读写、事件推送与父进程监视。
 *
 * @details
 * 本类是契约 [docs/widget-host.md] §1、§2、§3 在宿主侧的落地：
 * - **连接**：`QLocalSocket` 连 dock 监听的同名管道，第一帧发 `host.hello`
 *   （`protocol` / `token` / `hostVersion` / `pid` / `widgetTypes`），等 dock 回 `ok:true`；
 *   握手超时、版本不符、被拒都直接退出（宿主没有令牌时同样退出，双击 exe 不会启动）；
 * - **令牌**：从环境变量 `MYDOCK_WIDGET_TOKEN` 读出后**立即 `qunsetenv()`**，
 *   子进程与后续读取者都拿不到它（契约 §2）；
 * - **分帧**：`WidgetCodec` 编解码；`decode()` 返回任何非 `Ok` 都断开退出（契约 §3 的
 *   「立即断开」，不做重同步）；
 * - **分发**：`host.ping` 回空响应、`host.shutdown` 先调注入的落盘回调再回响应并退出，
 *   其余 dock→宿主方法交给注入的 `HostRequestHandler`——**连接层不认识 `WidgetStore`**，
 *   因此可以脱离宿主逻辑单测；
 * - **孤儿防护**：管道断开立即退出；另持有 dock 的进程句柄（`OpenProcess(SYNCHRONIZE)`）
 *   配 `QWinEventNotifier`，dock 结束时自己也退出（契约 §1）。
 *
 * @note
 * - 管道名规则 `widgetHostPipeName()` **两端共用**，所以放在本文件里：dock 侧
 *   `HostSupervisor` 也 include 它，避免两边各写一份命名逻辑而对不上。
 * - 用户名与会话号都只用 kernel32：用户名取环境变量 `USERNAME`（dock 拉起宿主时继承，
 *   两边必然相同），会话号取 `ProcessIdToSessionId`，都失败时分别退回 `USERPROFILE`
 *   目录名与 `WTSGetActiveConsoleSessionId`，最终兜底 `"user"` / `"0"`——保证任何时候
 *   都能算出一个确定的名字，而不是抛错。
 * - 全部方法只在 GUI 线程调用；写操作不阻塞（`QLocalSocket::write` 只是入队）。
 *
 * @warning 连接层不缓存请求状态：`host.hello` 之外，宿主只发事件、不发请求。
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

#include "widgets/host/WidgetProtocol.hpp"

class QLocalSocket;
class QTimer;
class QWinEventNotifier;

namespace my_dock::widgets
{
/// 握手超时（毫秒）：宿主连上后这么久还没完成 `host.hello` 就按失败处理。
/// @note 定义在这里而不是 HostSupervisor.hpp：两端都要用，且本文件是两端共用的最小依赖。
inline constexpr qint32 kHostHandshakeTimeoutMs = 3000;

/// 管道名前缀（契约 §2）：完整名为 `my_dock-widgets-<用户名>-<会话号>`。
inline QString widgetHostPipePrefix()
{
    return QStringLiteral("my_dock-widgets");
}

/**
 * @brief 取当前用户名（用于管道名）。
 * @return 环境变量 `USERNAME`；缺失时退回 `USERPROFILE` 目录名，最后退回 `user`。
 * @note 只读环境：dock 拉起宿主时环境被继承，两端必然算出同一个名字。
 */
QString currentUserName();

/**
 * @brief 取当前进程所在的会话号（用于管道名）。
 * @return 十进制会话号字符串；`ProcessIdToSessionId` 失败时退回
 *         `WTSGetActiveConsoleSessionId()`，都失败时退回 `0`。
 * @note 与单实例套接字的口径一致：同一用户的不同会话（远程桌面）各自一个宿主。
 */
QString currentSessionId();

/**
 * @brief 计算小部件管道名（契约 §2）。
 * @return `my_dock-widgets-<用户名>-<会话号>`。
 */
QString widgetHostPipeName();

/**
 * @brief 一次请求的处理结果（宿主侧）。
 *
 * @note 用值语义的结构而不是异常：业务代码不抛异常（见 [docs/cpp-typle.md] 第十章）。
 */
struct HostReply
{
    bool ok{false};                       ///< 成功为 true
    QJsonValue result;                    ///< 成功时的结果
    ErrorCode code{ErrorCode::Internal};  ///< 失败时的错误码
    QString message;                      ///< 失败时的可读说明（只进日志）

    /**
     * @brief 构造成功结果。
     * @param value 结果值。
     * @return 成功的结果结构。
     */
    static HostReply success(const QJsonValue& value = QJsonValue());

    /**
     * @brief 构造失败结果。
     * @param errorCode 错误码。
     * @param errorMessage 可读说明。
     * @return 失败的结果结构。
     */
    static HostReply failure(ErrorCode errorCode, const QString& errorMessage);
};

/// 请求处理器：由宿主注入，负责 `widget.*` / `host.setSkin` 的实际语义。
using HostRequestHandler = std::function<HostReply(WidgetMethod method, const QJsonObject& params)>;

/**
 * @brief 宿主与 dock 之间的唯一连接。
 *
 * @details 生命周期：`start()` → 连上并发 `host.hello` → `ready()` → 收请求 / 发事件 →
 * 任一方断开或以任何理由失败 → `exitRequested()`，宿主主函数据此结束事件循环。
 */
class HostConnection final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 连接参数。
     */
    struct Options
    {
        QString pipeName;         ///< 管道名；空表示 `widgetHostPipeName()`
        QString token;            ///< 令牌；空表示读环境变量并删除
        QString hostVersion;      ///< 宿主版本号，写进 `host.hello`
        QStringList widgetTypes;  ///< 宿主声明支持的实例类型名
        qint32 handshakeTimeoutMs{kHostHandshakeTimeoutMs};  ///< 握手超时
        qint64 dockProcessId{0};                             ///< dock 进程 id；0 表示自动探测父进程
        bool watchDockProcess{true};                         ///< 是否监视 dock 进程，防止成为孤儿
    };

    /**
     * @brief 用默认参数构造（管道名与令牌都从环境/系统推导）。
     * @param parent 可选的 QObject 父对象。
     */
    explicit HostConnection(QObject* parent = nullptr);

    /**
     * @brief 用显式参数构造。
     * @param options 连接参数，按值保存。
     * @param parent 可选的 QObject 父对象。
     */
    explicit HostConnection(const Options& options, QObject* parent = nullptr);

    ~HostConnection() override;

    /**
     * @brief 注入请求处理器。
     * @param handler 处理器；传空函数对象表示拒绝所有请求（回 `unknown_method`）。
     */
    void setRequestHandler(HostRequestHandler handler);

    /**
     * @brief 注入「退出前落盘」回调（`host.shutdown` 与正常退出时调用）。
     * @param handler 回调；应当幂等，失败要自己记日志。
     */
    void setShutdownHandler(std::function<void()> handler);

    /**
     * @brief 取连接参数里的宿主版本号。
     * @return 版本字符串；未配置时为空。
     */
    QString hostVersion() const;

    /**
     * @brief 开始连接：读令牌（并立刻删除）、连管道、发 `host.hello`。
     * @param error 可选错误输出；只在**同步**失败（没有令牌）时写入原因。
     * @return 已发起连接返回 true；没有令牌返回 false（调用方应直接退出）。
     * @note 后续失败（连不上、握手被拒、协议错误、管道断开）一律经 `exitRequested()` 上报。
     */
    bool start(QString* error = nullptr);

    /// @brief 是否已通过握手。
    bool isReady() const;

    /// @brief 实际使用的管道名。
    QString pipeName() const;

    /**
     * @brief 推一条事件给 dock。
     * @param method 事件方法（必须是宿主 → dock 方向）。
     * @param params 事件参数。
     * @return 已写入返回 true；未握手或写失败返回 false（已记日志）。
     */
    bool sendEvent(WidgetMethod method, const QJsonObject& params = {});

signals:
    /// @brief 握手完成，可以收发命令。
    void ready();

    /**
     * @brief 需要结束宿主进程。
     * @param exitCode 建议的退出码（0 正常关闭，1 协议或连接失败）。
     * @param reason 可读原因，已写日志。
     * @note 一个连接只会发一次：发出后宿主的其他收发都会被忽略。
     */
    void exitRequested(qint32 exitCode, QString reason);

private:
    /**
     * @brief 把一条消息编码并写入管道。
     * @param message 待发送消息。
     * @return 已写入返回 true。
     */
    bool writeMessage(const Message& message);

    /**
     * @brief 发一条失败响应（`error` 对象）。
     * @param id 请求 id。
     * @param code 错误码。
     * @param errorMessage 可读说明。
     */
    void writeErrorResponse(qint32 id, ErrorCode code, QStringView errorMessage);

    /// @brief 连接建立后的第一件事：发 `host.hello` 并启动握手超时。
    void sendHello();

    /// @brief 读套接字并逐帧解码；解码失败立即退出。
    void onSocketReadyRead();

    /**
     * @brief 分发一条已解出的消息。
     * @param message 消息。
     */
    void handleMessage(const Message& message);

    /**
     * @brief 处理 dock 发来的请求。
     * @param message 请求消息。
     */
    void handleRequest(const Message& message);

    /**
     * @brief 处理 dock 发来的响应（只可能是 `host.hello` 的响应）。
     * @param message 响应消息。
     */
    void handleResponse(const Message& message);

    /**
     * @brief 结束宿主：发信号、断开连接（只生效一次）。
     * @param exitCode 建议退出码。
     * @param reason 可读原因。
     */
    void requestExit(qint32 exitCode, const QString& reason);

    /**
     * @brief 打开 dock 进程句柄并挂上退出通知。
     * @param dockProcessId dock 进程 id；0 表示先探测父进程。
     * @return 已挂上返回 true；探测或打开失败返回 false（只记 warning，不影响连通性）。
     */
    bool watchDockProcess(qint64 dockProcessId);

    /**
     * @brief 释放 dock 进程句柄与通知器。
     * @note 必须先销毁通知器再 `CloseHandle`：`QWinEventNotifier` 的注销依赖句柄有效。
     */
    void releaseDockWatch();

    Options m_options;                          ///< 连接参数
    QLocalSocket* m_socket{nullptr};            ///< 与 dock 的连接
    QTimer* m_handshakeTimer{nullptr};          ///< 握手超时
    QWinEventNotifier* m_dockWatcher{nullptr};  ///< dock 进程退出通知（仅 Windows）
    void* m_dockHandle{nullptr};                ///< `OpenProcess(SYNCHRONIZE)` 的句柄
    QByteArray m_receiveBuffer;                 ///< 接收缓冲（可能含半帧）
    HostRequestHandler m_requestHandler;        ///< 请求处理器
    std::function<void()> m_shutdownHandler;    ///< 退出前落盘回调
    QString m_pipeName;                         ///< 实际管道名
    QString m_token;                            ///< 令牌（读后即从环境删除）
    qint64 m_dockProcessId{0};                  ///< dock 进程 id（0 表示未知）
    qint32 m_handshakeRequestId{0};             ///< `host.hello` 的请求 id
    bool m_ready{false};                        ///< 是否已握手
    bool m_exitSent{false};                     ///< 是否已发出退出请求
};

/**
 * @brief 探测当前进程的父进程 id。
 * @return 父进程 id；探测失败返回 0。
 * @note 宿主的父进程就是 dock（由 `QProcess` 拉起），因此不需要额外传参；
 *       用 Toolhelp 快照而不是 `NtQueryInformationProcess`，避免依赖未文档化接口。
 */
qint64 parentProcessId();
}  // namespace my_dock::widgets
