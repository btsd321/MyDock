/**
 * @file   ProcessSupervisor.hpp
 * @brief  父进程侧的通用子进程监督：拉起、握手校验、心跳、退避重启与正常关闭。
 *
 * @details
 * 契约 docs/ipc.md 在父进程侧的落地，业务层（小部件宿主、壁纸宿主）只需提供参数并消费信号：
 * - **拉起**：用 `QProcess` 启动 `Options::executablePath`，每次拉起前生成
 *   `tokenBytes` 字节的随机令牌（十六进制）写入环境变量 `tokenEnvironmentVariable`；
 * - **管道**：`QLocalServer` 监听 `pipeName`，只允许当前用户连接
 *   （`QLocalServer::UserAccessOption`）；同一时刻只接受一条连接；
 * - **握手 / 请求 / 心跳**：交给 `ProtocolChannel`，成功响应、失败与事件原样转成信号；
 * - **重启**：失败一次记一次崩溃，按 `RestartPolicy` 退避重启；预算耗尽进入 `GaveUp`。
 *   这是终态，要恢复只能重建监督者（通常即重启 dock）；
 * - **关闭**：`shutdown()` 发 `channel.shutdownMethod`，`shutdownTimeoutMs` 内未退出就 `kill()`。
 *
 * 状态机：
 * ```
 * Stopped --start()--> Starting --握手通过--> Ready
 * Starting/Ready --失败且预算未耗尽--> Restarting --退避到期--> Starting
 * Starting/Ready --失败且预算耗尽----> GaveUp（终态）
 * Stopped/Restarting --监听失败或程序缺失--> GaveUp（不记崩溃、不查预算）
 * Starting/Ready --shutdown() 后进程退出--> Stopped
 * ```
 *
 * @note
 * - 全部异步：只挂事件循环里的定时器与套接字信号，不做阻塞等待（唯一例外是析构时对已被
 *   `kill()` 的子进程做一次有上限的 `waitForFinished()`，否则会留孤儿进程）。
 * - 用户可见的文本全部来自 `Options::texts`，业务层按自己的措辞填写。
 * - 只依赖 QtCore + QtNetwork；全部方法只在 GUI 线程调用。
 *
 * @warning `start()` 之后必须由调用方在退出前调 `shutdown()`：仅靠析构会强制结束子进程，
 *          丢掉它待落盘的数据。
 */

#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringView>
#include <QtGlobal>

#include "ipc/ProtocolChannel.hpp"
#include "ipc/RestartPolicy.hpp"

class QLocalServer;
class QTimer;

namespace my_dock::ipc
{
/// 正常退出等待（毫秒）：关闭方法发出后这么久子进程还没退出就 `kill()`。
inline constexpr qint32 kDefaultShutdownTimeoutMs = 2000;

/// 令牌字节数：128 位。
inline constexpr qint32 kDefaultTokenBytes = 16;

/**
 * @brief 通用子进程监督者。
 */
class ProcessSupervisor final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 监督者的运行状态。
     */
    enum class State : qint32
    {
        Stopped = 0,     ///< 没有运行，也没有待执行的重启（初始状态、正常关闭后）
        Starting = 1,    ///< 已拉起进程，等待连接与握手
        Ready = 2,       ///< 握手完成，可以收发命令
        Restarting = 3,  ///< 崩溃后等待退避定时器到期
        GaveUp = 4       ///< 崩溃超预算或子进程不可用，已停止重启（终态）
    };
    Q_ENUM(State)

    /**
     * @brief 用户可见文本（经 `processError()` 与失败请求的说明透出）。
     *
     * @note 带 `%1` 的条目由本类填入参数：监听错误原因、程序路径、超时毫秒数、连续超时次数、
     *       失败原因。
     */
    struct Texts
    {
        QString listenFailed{QStringLiteral("无法监听管道：%1")};           ///< 参数：错误原因
        QString executableMissing{QStringLiteral("找不到子进程程序：%1")};  ///< 参数：程序路径
        QString heartbeatLost{QStringLiteral("子进程无响应，正在重启")};    ///< 心跳丢失时上报
        QString gaveUp{QStringLiteral("%1，已停止重启")};                   ///< 参数：失败原因
        QString startFailed{QStringLiteral("子进程启动失败")};              ///< 启动失败的原因
        QString crashed{QStringLiteral("子进程反复崩溃")};                  ///< 进程异常退出的原因
        QString disconnected{QStringLiteral("子进程连接断开")};             ///< 在途请求的失败说明
        QString closed{QStringLiteral("子进程已关闭")};  ///< 正常关闭后的失败说明
        QString exited{QStringLiteral("子进程已退出")};  ///< 异常退出后的失败说明
        QString handshakeTimeout{QStringLiteral("子进程 %1 ms 内没有完成握手")};  ///< 参数：毫秒
        QString heartbeatTimeouts{QStringLiteral("子进程连续 %1 次心跳超时")};    ///< 参数：次数
    };

    /**
     * @brief 运行参数。
     */
    struct Options
    {
        QString executablePath;                                   ///< 子进程可执行文件绝对路径
        QString pipeName;                                         ///< 监听的管道名
        QString tokenEnvironmentVariable;                         ///< 承载令牌的环境变量名
        qint32 tokenBytes{kDefaultTokenBytes};                    ///< 令牌字节数（4 的倍数）
        ProtocolChannel::Options channel;                         ///< 协议通道参数
        qint32 handshakeTimeoutMs{kDefaultHandshakeTimeoutMs};    ///< 握手超时
        qint32 shutdownTimeoutMs{kDefaultShutdownTimeoutMs};      ///< 正常退出等待
        qint32 backoffBaseMs{kDefaultBackoffBaseMs};              ///< 退避起始间隔
        qint32 backoffMaxMs{kDefaultBackoffMaxMs};                ///< 退避上限
        qint32 crashBudgetWindowMs{kDefaultCrashBudgetWindowMs};  ///< 崩溃预算窗口
        qint32 crashBudgetCount{kDefaultCrashBudgetCount};        ///< 崩溃预算次数
        Texts texts;                                              ///< 用户可见文本
    };

    /**
     * @brief 构造监督者。
     * @param options 运行参数，按值保存。
     * @param parent 可选的 QObject 父对象。
     * @note 构造不做任何 IO，也不启动子进程：必须显式调 `start()`。
     */
    explicit ProcessSupervisor(const Options& options, QObject* parent = nullptr);

    /// @brief 析构：停掉定时器与连接，先摘掉进程信号再强制结束仍在运行的子进程。
    ~ProcessSupervisor() override;

    Q_DISABLE_COPY(ProcessSupervisor)

    /**
     * @brief 与当前程序同目录的可执行文件路径。
     * @param baseName 不含扩展名的文件名。
     * @return 绝对路径；Windows 上自动补 `.exe`。
     */
    static QString siblingExecutablePath(QStringView baseName);

    /**
     * @brief 启动子进程：监听管道、生成令牌、拉起进程。
     * @note 幂等：已在运行、正在退避或已放弃重启时调用不会重复拉起（`GaveUp` 是终态）。
     *       监听失败或程序缺失时发 `processError()` 并进入 `GaveUp`。
     */
    void start();

    /**
     * @brief 正常关闭子进程：发关闭方法，`shutdownTimeoutMs` 内未退出就 `kill()`。
     * @note 异步：本函数立即返回，状态在进程真正退出后变成 `Stopped`；关闭期间不会重启。
     */
    void shutdown();

    /**
     * @brief 发一条带超时的请求。
     * @param method 方法名（父进程 → 子进程方向）。
     * @param params 参数。
     * @note 未就绪时同步发 `requestFailed()`（错误码 `not_ready`）。
     */
    void sendRequest(const QString& method, const QJsonObject& params = {});

    /// @brief 当前状态。
    State state() const;

    /// @brief 子进程是否在运行。
    bool isRunning() const;

    /// @brief 子进程 id；没在运行时返回 0。
    qint64 processId() const;

    /// @brief 实际使用的管道名。
    QString pipeName() const;

    /// @brief 最近一次握手请求的参数（不含传输专用的 `token`）；还没握手过时为空对象。
    QJsonObject helloParams() const;

signals:
    /**
     * @brief 状态变化。
     * @param state 新状态。
     */
    void stateChanged(my_dock::ipc::ProcessSupervisor::State state);

    /**
     * @brief 握手完成，可以发请求。
     * @param peerPid 子进程在握手里上报的 pid。
     * @param helloParams 握手请求的参数，已去掉传输专用的 `token`。
     */
    void ready(qint32 peerPid, QJsonObject helloParams);

    /**
     * @brief 需要让用户知道的错误（程序缺失、监听失败、心跳丢失、停止重启）。
     * @param message 可读说明，来自 `Options::texts`。
     */
    void processError(QString message);

    /**
     * @brief 某条请求失败：对端回了错误响应、请求超时，或子进程当时不可用。
     * @param method 方法名。
     * @param errorCode 错误码：对端错误码，或本地失败原因
     *        （`errorTimeout()` / `errorNotReady()` / `errorIo()` / `errorDisconnected()`）。
     * @param message 可读说明。
     */
    void requestFailed(QString method, QString errorCode, QString message);

    /**
     * @brief 收到成功响应。
     * @param method 对应请求的方法名。
     * @param requestParams 原请求参数。
     * @param result 响应结果。
     */
    void responseReceived(QString method, QJsonObject requestParams, QJsonValue result);

    /**
     * @brief 收到子进程事件。
     * @param method 事件方法名。
     * @param params 事件参数。
     */
    void eventReceived(QString method, QJsonObject params);

private:
    /**
     * @brief 切换状态并在真的变化时发信号。
     * @param state 新状态。
     */
    void setState(State state);

    /**
     * @brief 真正发起一次拉起：监听、生成令牌、启动进程、开始握手计时。
     * @note 失败时发 `processError()` 并进入 `GaveUp`，不会无限重试。`QProcess::start()`
     *       同步失败（进程不在运行）时不再写 `Starting`：`errorOccurred` 已经按一次失败
     *       收尾，覆盖状态会让监督者卡在 `Starting`。
     */
    void launchAttempt();

    /**
     * @brief 一次失败的统一收尾：记崩溃、退避重启或放弃。
     * @param reason 可读原因，只在预算耗尽时拼进 `processError()`。
     * @note 必须由「进程已经不在运行」的路径调用，否则会排出两个重启；会先停掉握手计时。
     */
    void onFailure(const QString& reason);

    /**
     * @brief 保证管道监听已就绪（`removeServer()` 后 `listen()`）。
     * @param error 失败时写入原因。
     * @return 已就绪（含本来就在监听）返回 true。
     */
    bool ensureListening(QString* error);

    /**
     * @brief 拉起子进程：生成令牌、写环境变量、启动进程。
     * @return 成功发起启动返回 true；程序缺失返回 false（已发 `processError()`）。
     */
    bool launchProcess();

    /// @brief 收下待处理的连接；第二个及以后的连接直接关闭，防止其他进程抢占。
    void onNewConnection();

    /**
     * @brief 握手通过：记参数、切 `Ready`、启动心跳并发 `ready()`。
     * @param peerPid 子进程上报的 pid。
     * @param helloParams 握手参数（不含 `token`）。
     */
    void onHandshakeSucceeded(qint32 peerPid, const QJsonObject& helloParams);

    /// @brief 通道断开：在途请求报失败；只有握手完成后才结束进程，握手阶段交给握手超时。
    void onChannelDisconnected();

    /**
     * @brief 按协议错误结束子进程（断开、`kill()`，由进程退出逻辑计入崩溃）。
     * @param reason 可读原因，写日志并作为在途请求的失败说明。
     */
    void failProtocol(const QString& reason);

    /// @brief 结束子进程（`kill()`），不改变状态：退出由 `onProcessFinished()` 收尾。
    void stopProcess();

    /**
     * @brief 进程退出的统一收尾：正常关闭 → `Stopped`；异常退出 → 记崩溃并排重启或放弃。
     * @param exitCode 退出码。
     * @param exitStatus 退出方式。
     */
    void onProcessFinished(qint32 exitCode, QProcess::ExitStatus exitStatus);

    /**
     * @brief 把子进程的输出按行转写到日志。
     * @param data 本次读到的字节。
     * @param stdErr true 表示来自 stderr（按 warning 记）。
     */
    void logProcessOutput(const QByteArray& data, bool stdErr);

    /**
     * @brief 生成随机令牌。
     * @return `tokenBytes × 2` 个十六进制字符。
     */
    QString generateToken() const;

    Options m_options;                    ///< 运行参数
    QLocalServer* m_server{nullptr};      ///< 管道监听；随本对象析构
    ProtocolChannel* m_channel{nullptr};  ///< 协议通道（分帧 / 握手 / 请求表 / 心跳）
    QProcess* m_process{nullptr};         ///< 子进程；随本对象析构
    QTimer* m_handshakeTimer{nullptr};    ///< 握手超时
    QTimer* m_backoffTimer{nullptr};      ///< 退避重启
    QTimer* m_shutdownTimer{nullptr};     ///< 正常退出等待
    RestartPolicy m_policy;               ///< 退避与崩溃预算
    QString m_token;                      ///< 本次拉起的令牌（十六进制）
    QJsonObject m_helloParams;            ///< 最近一次握手参数
    QElapsedTimer m_handshakeClock;       ///< 从拉起子进程到握手完成的计时（只用于日志）
    State m_state{State::Stopped};        ///< 当前状态
    bool m_shuttingDown{false};           ///< 是否处于正常关闭流程
};

/**
 * @brief 把状态转成可读文本。
 * @param state 状态。
 * @return 形如 `ready` 的小写英文短名，只用于日志与用例断言。
 */
QString processStateName(ProcessSupervisor::State state);
}  // namespace my_dock::ipc
