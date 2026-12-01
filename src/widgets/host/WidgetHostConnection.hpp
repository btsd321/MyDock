/**
 * @file   WidgetHostConnection.hpp
 * @brief  宿主侧的小部件连接：把通用子进程连接 `ipc::ChildConnection` 配成小部件协议。
 *
 * @details
 * 连管道、令牌读取后 `qunsetenv()`、握手、分帧、心跳应答与父进程监视都由
 * `ipc::ChildConnection` 完成（契约 [docs/ipc.md]）。本类只负责小部件专属的部分
 * （契约 [docs/widget-host.md]）：
 * - 管道名 `my_dock-widgets-<用户名>-<会话号>`、令牌环境变量 `MYDOCK_WIDGET_TOKEN`；
 * - `host.hello` 的业务参数 `hostVersion` / `widgetTypes`；
 * - 方法名 ↔ `WidgetMethod`、`ErrorCode` ↔ 线上错误码的转换，业务请求交给注入的
 *   `HostRequestHandler`——**连接层不认识 `WidgetStore`**，可以脱离宿主逻辑单测。
 *
 * @note 全部方法只在 GUI 线程调用；写操作不阻塞。
 */

#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <functional>

#include "widgets/host/WidgetProtocol.hpp"

namespace my_dock::ipc
{
class ChildConnection;
}

namespace my_dock::widgets
{
/**
 * @brief 计算小部件管道名。
 * @return `my_dock-widgets-<用户名>-<会话号>`；dock 与宿主两端共用这一处规则。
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
class WidgetHostConnection final : public QObject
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
     * @brief 用默认参数构造（管道名与令牌都从环境 / 系统推导）。
     * @param parent 可选的 QObject 父对象。
     */
    explicit WidgetHostConnection(QObject* parent = nullptr);

    /**
     * @brief 用显式参数构造。
     * @param options 连接参数，按值保存。
     * @param parent 可选的 QObject 父对象。
     */
    explicit WidgetHostConnection(const Options& options, QObject* parent = nullptr);

    /**
     * @brief 断开与宿主进程的连接。
     * @note 析构内部 `ipc::ChildConnection`：释放管道 / 套接字并停止监视 dock 进程，
     *       注入的请求与关闭回调随之失效。它只负责连接，宿主进程由 dock 侧的进程监督者结束，
     *       这里不发 `host.shutdown`（正常退出走监督者的 `shutdownHost()`）。
     */
    ~WidgetHostConnection() override;

    Q_DISABLE_COPY(WidgetHostConnection)

    /**
     * @brief 注入请求处理器。
     * @param handler 处理器；传空函数对象表示拒绝所有业务请求（回 `unknown_method`）。
     */
    void setRequestHandler(HostRequestHandler handler);

    /**
     * @brief 注入「退出前落盘」回调（收到 `host.shutdown` 时调用）。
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
     * @return 已写入返回 true；未握手、方向错误或写失败返回 false（已记日志）。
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
    Options m_options;                       ///< 连接参数
    ipc::ChildConnection* m_child{nullptr};  ///< 通用子进程连接；本对象的子对象
    HostRequestHandler m_requestHandler;     ///< 业务请求处理器
};
}  // namespace my_dock::widgets
