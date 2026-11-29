/**
 * @file   HostSupervisor.hpp
 * @brief  dock 侧的小部件宿主监督者：拉起、握手校验、心跳、退避重启与命令转发。
 *
 * @details
 * 本类是契约 [docs/widget-host.md] §1、§2、§4 在 dock 侧的落地：
 * - **拉起**：用 `QProcess` 启动与 dock 同目录的 `my_dock_widgets.exe`，每次拉起前生成
 *   128 位随机令牌写入环境变量 `MYDOCK_WIDGET_TOKEN`（`tokenEnvironmentVariable()`）；
 * - **管道**：`QLocalServer` 监听 `my_dock-widgets-<用户名>-<会话号>`，只允许当前用户连接
 *   （`QLocalServer::UserAccessOption`）；管道名规则与宿主侧共用
 *   `HostConnection.hpp` 里的 `widgetHostPipeName()`，两端不会各算一份；
 * - **握手**：宿主连上后的第一帧必须是 `host.hello`，`protocol` 与 `token` 都要对得上，
 *   否则断开并结束宿主；握手完成前的其他帧、以及宿主发来的请求一律按协议错误处理；
 * - **请求 / 响应**：自增 `id`，成功的响应按方法分发到信号，失败的响应与超时走
 *   `commandFailed()`，不会静默吞掉；
 * - **心跳**：每 `pingIntervalMs` 发一次 `host.ping`，`pingTimeoutMs` 内没响应记一次超时，
 *   连续 `maxPingTimeouts` 次就结束宿主并计入崩溃；
 * - **重启**：按 1、2、4、8、16 秒退避；`crashBudgetWindowMs` 内崩溃次数超过
 *   `crashBudgetCount` 次即停止重启（`HostState::GaveUp`），由 dock 显示「小部件宿主已停止
 *   （点击重启）」，用户点击后调 `restartHost()` 并清零预算。
 *
 * @note
 * - 全部异步：只挂事件循环里的定时器与套接字信号，不做阻塞等待（唯一例外是析构时对已被
 *   `kill()` 的子进程做一次有上限的 `waitForFinished()`，否则会留孤儿进程）。
 * - **不读 `widgets.json`**：实例状态一律来自 `widget.list` 的响应与 `widget.changed` 事件
 *   （契约 §5），本类只缓存最近一次全量列表供 UI 取用。
 * - `*` 的取反语义由调用方（dock UI）决定：这里只提供 `setAllVisible(bool)`。
 * - 信号里的 `QList<WidgetInstance>` 按 GUI 线程直连使用；如需跨线程队列连接，调用方要
 *   自己 `qRegisterMetaType`。
 *
 * @warning `start()` 之后必须由调用方在 dock 退出前调 `shutdownHost()`：仅靠析构会强制
 *          结束宿主，丢掉待落盘的实例数据。
 */

#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QLoggingCategory>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "widgets/host/HostConnection.hpp"
#include "widgets/host/HostProtocolChannel.hpp"
#include "widgets/host/WidgetProtocol.hpp"
#include "widgets/host/WidgetTypes.hpp"

class QLocalServer;
class QTimer;

namespace my_dock::widgets
{
/// 监督者的日志分类 `mydock.widgets.host`（定义在 HostSupervisor.cpp）。
Q_DECLARE_LOGGING_CATEGORY(lcHostSupervisor)

/// 宿主可执行文件名（不含扩展名）：与 dock 同目录，由 F 在根 `CMakeLists.txt` 建目标。
inline QString widgetHostExecutableBaseName()
{
    return QStringLiteral("my_dock_widgets");
}

/// 正常退出等待（毫秒）：`host.shutdown` 发出后这么久宿主还没退出就 `kill()`（契约 §1）。
inline constexpr qint32 kHostShutdownTimeoutMs = 2000;

/// 退避起始间隔（毫秒）：1 秒起步。
inline constexpr qint32 kHostBackoffBaseMs = 1000;

/// 退避上限（毫秒）：16 秒封顶。
inline constexpr qint32 kHostBackoffMaxMs = 16000;

/// 崩溃预算窗口（毫秒）：10 分钟。
inline constexpr qint32 kHostCrashBudgetWindowMs = 10 * 60 * 1000;

/// 崩溃预算次数：窗口内崩溃**超过**这个次数即停止重启（即第 6 次）。
inline constexpr qint32 kHostCrashBudgetCount = 5;

/// 令牌字节数：128 位。
inline constexpr qint32 kHostTokenBytes = 16;

/**
 * @brief 重启策略：退避档位与崩溃预算（契约 §4）。
 *
 * @details
 * 与套接字、进程都无关：只看它就能推理「这次失败之后该等多久、还该不该继续重启」。
 * 拆出来是为了让 `HostSupervisor` 只剩下进程与状态机的代码，策略本身可以被单独读。
 *
 * @note 时间戳用调用方传入的毫秒值（`QDateTime::currentMSecsSinceEpoch()`），策略本身
 *       不读时钟，行为因此可复现。
 */
class HostRestartPolicy final
{
public:
    /**
     * @brief 用默认值构造。
     * @note 默认值即生产参数；用例通过 `configure()` 换成毫秒级小值。
     */
    HostRestartPolicy() = default;

    /**
     * @brief 设置参数。
     * @param backoffBaseMs 退避起始间隔（毫秒）。
     * @param backoffMaxMs 退避上限（毫秒）。
     * @param budgetWindowMs 崩溃预算窗口（毫秒）。
     * @param budgetCount 窗口内允许的崩溃次数（超过即停止重启）。
     */
    void configure(qint32 backoffBaseMs, qint32 backoffMaxMs, qint32 budgetWindowMs,
                   qint32 budgetCount)
    {
        m_backoffBaseMs = qMax<qint32>(1, backoffBaseMs);
        m_backoffMaxMs = qMax(m_backoffBaseMs, backoffMaxMs);
        m_budgetWindowMs = qMax<qint32>(1, budgetWindowMs);
        m_budgetCount = qMax<qint32>(0, budgetCount);
        reset();
    }

    /**
     * @brief 记录一次崩溃。
     * @param nowMs 当前毫秒时间戳。
     */
    void recordCrash(qint64 nowMs)
    {
        m_crashTimes.append(nowMs);
        prune(nowMs);
    }

    /**
     * @brief 判断预算是否耗尽。
     * @return 窗口内崩溃次数**超过** `budgetCount` 返回 true。
     * @note 用「超过」而不是「达到」：契约写的是「10 分钟内崩溃超过 5 次」（第 6 次）。
     */
    bool budgetExhausted() const
    {
        return m_crashTimes.size() > static_cast<qsizetype>(m_budgetCount);
    }

    /**
     * @brief 计算下一次重启的退避毫秒数。
     * @return `backoffBaseMs × 2^(连续失败次数-1)`，封顶 `backoffMaxMs`。
     * @note 每调用一次就推进一档（1、2、4、8、16 秒），封顶后不再增长。
     */
    qint32 nextBackoffMs()
    {
        qint64 delay = m_backoffBaseMs;
        const qint32 steps = qBound<qint32>(1, m_consecutiveFailures, 8);
        for (qint32 index = 1; index < steps && delay < m_backoffMaxMs; ++index)
        {
            delay *= 2;
        }
        m_consecutiveFailures += 1;
        return static_cast<qint32>(qMin<qint64>(delay, m_backoffMaxMs));
    }

    /// @brief 清零全部记录与退避档位（手动重启用）。
    void reset()
    {
        m_crashTimes.clear();
        m_consecutiveFailures = 0;
    }

    /// @brief 窗口内的崩溃次数。
    qsizetype crashCount() const
    {
        return m_crashTimes.size();
    }

private:
    /// @brief 丢掉窗口外的崩溃记录。
    void prune(qint64 nowMs) const
    {
        const qint64 oldest = nowMs - m_budgetWindowMs;
        while (!m_crashTimes.isEmpty() && m_crashTimes.first() < oldest)
        {
            m_crashTimes.removeFirst();
        }
    }

    mutable QList<qint64> m_crashTimes;                 ///< 崩溃时间戳（毫秒）
    qint32 m_backoffBaseMs{kHostBackoffBaseMs};         ///< 退避起始间隔
    qint32 m_backoffMaxMs{kHostBackoffMaxMs};           ///< 退避上限
    qint32 m_budgetWindowMs{kHostCrashBudgetWindowMs};  ///< 预算窗口
    qint32 m_budgetCount{kHostCrashBudgetCount};        ///< 预算次数
    qint32 m_consecutiveFailures{0};                    ///< 连续失败次数（决定退避档位）
};

/**
 * @brief 宿主监督者：dock 侧唯一的宿主生命周期与命令入口。
 *
 * @details 状态机（`HostState`）：
 * ```
 * Stopped --start()--> Starting --host.hello ok--> Ready
 *    ^                    |                          |
 *    |                    +-- 进程退出 / 握手失败 ---+
 *    |                                               |
 *    +--shutdownHost()-------------------------------+
 * Starting/Ready --失败且预算未耗尽--> Restarting --退避到期--> Starting
 * Starting/Ready --失败且预算耗尽----> GaveUp --restartHost()--> Starting
 * ```
 */
class HostSupervisor final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 监督者的运行状态。
     *
     * @note `GaveUp` 是给 UI 的明确信号：显示「小部件宿主已停止（点击重启）」，只提供
     *       `restartHost()` 一条恢复路径（或等用户重启 dock）。
     */
    enum class HostState : qint32
    {
        Stopped = 0,     ///< 没有运行，也没有待执行的重启（初始状态、正常关闭后）
        Starting = 1,    ///< 已拉起进程，等待连接与 `host.hello`
        Ready = 2,       ///< 握手完成，可以收发命令
        Restarting = 3,  ///< 崩溃后等待退避定时器到期
        GaveUp = 4       ///< 崩溃次数超过预算，已停止重启，等用户手动重启
    };
    Q_ENUM(HostState)

    /**
     * @brief 可注入的运行参数。
     *
     * @note 生产代码用 `HostSupervisor(QObject*)`（全部取上面的常量）；用例用带
     *       `Options` 的构造函数把路径、管道名与各超时换成小值，否则单条崩溃用例要等
     *       16 秒退避。该构造函数只在定义了 `MYDOCK_TESTING` 的目标里可见。
     */
    struct Options
    {
        QString hostExecutablePath;  ///< 宿主可执行文件绝对路径；空表示 dock 同目录下的默认名
        QString pipeName;            ///< 管道名；空表示按 `widgetHostPipeName()` 计算
        qint32 handshakeTimeoutMs{kHostHandshakeTimeoutMs};    ///< 握手超时
        qint32 requestTimeoutMs{kHostRequestTimeoutMs};        ///< 请求响应超时
        qint32 shutdownTimeoutMs{kHostShutdownTimeoutMs};      ///< 正常退出等待
        qint32 pingIntervalMs{kPingIntervalMs};                ///< 心跳间隔
        qint32 pingTimeoutMs{kPingTimeoutMs};                  ///< 单次心跳超时
        qint32 maxPingTimeouts{kMaxPingTimeouts};              ///< 连续心跳超时上限
        qint32 backoffBaseMs{kHostBackoffBaseMs};              ///< 退避起始间隔
        qint32 backoffMaxMs{kHostBackoffMaxMs};                ///< 退避上限
        qint32 crashBudgetWindowMs{kHostCrashBudgetWindowMs};  ///< 崩溃预算窗口
        qint32 crashBudgetCount{kHostCrashBudgetCount};        ///< 崩溃预算次数
    };

    /**
     * @brief 用生产默认参数构造。
     * @param parent 可选的 QObject 父对象。
     * @note 构造不做任何 IO，也不启动宿主：必须显式调 `start()`。
     */
    explicit HostSupervisor(QObject* parent = nullptr);

#ifdef MYDOCK_TESTING
    /**
     * @brief 用注入参数构造（只给用例用）。
     * @param options 运行参数，按值保存。
     * @param parent 可选的 QObject 父对象。
     * @note 只在定义 `MYDOCK_TESTING` 的目标里可见，生产目标没有该宏，误用会直接编译失败。
     */
    explicit HostSupervisor(const Options& options, QObject* parent = nullptr);
#endif

    ~HostSupervisor() override;

    // ---- 生命周期 ----

    /**
     * @brief 启动宿主：监听管道、生成令牌、拉起进程。
     * @note 幂等：已在运行、正在退避或已放弃重启时调用不会重复拉起（`GaveUp` 请用
     *       `restartHost()`）。监听失败或宿主程序缺失时发 `hostError()` 并进入 `GaveUp`。
     */
    void start();

    /**
     * @brief 正常关闭宿主：发 `host.shutdown`，`shutdownTimeoutMs` 内未退出就 `kill()`。
     * @note 异步：本函数立即返回，状态在进程真正退出后变成 `Stopped`；关闭期间不会重启。
     *       析构时若宿主仍在运行，会强制结束（不允许留下孤儿进程）。
     */
    void shutdownHost();

    /**
     * @brief 手动重启宿主并清零崩溃预算（UI「小部件宿主已停止（点击重启）」用）。
     * @note 先结束仍在运行的宿主进程，再按 `start()` 的流程重新拉起。
     */
    void restartHost();

    /// @brief 当前状态。
    HostState state() const;

    /// @brief 宿主进程是否在运行。
    bool isHostRunning() const;

    /// @brief 宿主进程 id；没在运行时返回 0。
    qint64 hostProcessId() const;

    /// @brief 实际使用的管道名。
    QString pipeName() const;

    /// @brief 宿主声明支持的小部件类型（取自 `host.hello` 的 `widgetTypes`）。
    QStringList hostWidgetTypes() const;

    /// @brief 最近一次全量实例列表（来自 `widget.list` 响应或 `widget.changed` 事件）。
    QList<WidgetInstance> instances() const;

    // ---- 命令入口（全部异步，失败经信号上报） ----

    /**
     * @brief 新增一个小部件实例（`widget.add`）。
     * @param type 内置类型。
     * @note 成功发 `widgetAdded()`；失败发 `commandFailed()`。
     */
    void widgetAdd(WidgetType type);

    /**
     * @brief 删除一个实例及其数据文件（`widget.remove`）。
     * @param instanceId 实例 id。
     */
    void widgetRemove(const QString& instanceId);

    /**
     * @brief 显示 / 隐藏一个实例（`widget.setVisible`）。
     * @param instanceId 实例 id，或 `"*"` 表示全部。
     * @param visible true 显示。
     */
    void widgetSetVisible(const QString& instanceId, bool visible);

    /**
     * @brief 显示 / 隐藏全部实例（`widget.setVisible` 的 `"*"` 形式）。
     * @param visible true 显示。
     * @note 取反语义由调用方决定（Alt+W 从最近一次 `instances()` 取反），本类不做记忆。
     */
    void setAllVisible(bool visible);

    /**
     * @brief 合并修改实例设置（`widget.configure`）。
     * @param instanceId 实例 id。
     * @param settings 待合并的设置字段（未给出的字段保持原值）。
     * @note 成功发 `widgetConfigured()`，带回宿主归一化后的设置。
     */
    void widgetConfigure(const QString& instanceId, const QJsonObject& settings);

    /// @brief 查询全部实例（`widget.list`）；结果经 `instancesChanged()` 发出。
    void widgetList();

    /**
     * @brief 转发当前皮肤（`host.setSkin`）。
     * @param skinId 皮肤标识。
     * @param cornerRadius 用户覆盖的圆角半径（逻辑像素）；负数表示沿用皮肤自己的值。
     * @param opacity 用户覆盖的不透明度百分比 0–100；负数表示沿用皮肤自己的值。
     */
    void setSkin(const QString& skinId, qint32 cornerRadius, qint32 opacity);

signals:
    /**
     * @brief 状态变化。
     * @param state 新状态。
     */
    void hostStateChanged(my_dock::widgets::HostSupervisor::HostState state);

    /**
     * @brief 握手完成，宿主可以接收命令。
     * @param pid 宿主进程 id。
     * @param widgetTypes 宿主声明支持的实例类型名（如 `clock`）。
     */
    void hostReady(qint32 pid, QStringList widgetTypes);

    /**
     * @brief 实例列表变化（`widget.list` 响应或 `widget.changed` 事件）。
     * @param instances 全量实例列表。
     */
    void instancesChanged(QList<my_dock::widgets::WidgetInstance> instances);

    /**
     * @brief 实例被崩溃隔离（`widget.quarantined` 事件）。
     * @param instanceId 实例 id。
     * @param reason 隔离原因（宿主给出的可读说明）。
     */
    void instanceQuarantined(QString instanceId, QString reason);

    /**
     * @brief 宿主上报的非致命错误（`host.error` 事件）。
     * @param message 可读说明。
     */
    void hostError(QString message);

    /**
     * @brief `widget.add` 成功。
     * @param type 新增实例的类型。
     * @param instanceId 宿主分配的实例 id。
     */
    void widgetAdded(my_dock::widgets::WidgetType type, QString instanceId);

    /**
     * @brief `widget.configure` 成功。
     * @param instanceId 实例 id。
     * @param settings 宿主归一化后的设置。
     */
    void widgetConfigured(QString instanceId, QJsonObject settings);

    /**
     * @brief 某条命令失败：宿主回了错误响应、命令超时，或宿主当时不可用。
     * @param method 线上方法名（如 `widget.add`）。
     * @param errorCode 错误码：协议错误码（`unknown_type` 等）、`timeout` 或 `not_ready`。
     * @param message 可读说明，可直接展示给用户。
     * @note 定时器与套接字都不做静默丢弃：调用方一定能看到失败。
     */
    void commandFailed(QString method, QString errorCode, QString message);

private:
    /**
     * @brief 切换状态并在真的变化时发信号。
     * @param state 新状态。
     */
    void setState(HostState state);

    /**
     * @brief 建立定时器与套接字信号连接（两个构造函数共用）。
     *
     * @note 析构顺序依赖父子树：定时器、`QLocalServer`、`QProcess` 都以本对象为父。
     */
    void initialize();

    /**
     * @brief 真正发起一次拉起：监听、生成令牌、启动进程、开始握手计时。
     * @note 失败时发 `hostError()` 并进入 `GaveUp`，不会无限重试。
     */
    void launchAttempt();

    /**
     * @brief 一次失败（崩溃、启动失败、协议错误）的统一收尾：记崩溃、退避重启或放弃。
     * @param reason 可读原因，只在预算耗尽时拼进 `hostError()`。
     * @note 必须由「进程已经不在运行」的路径调用，否则会排出两个重启。
     */
    void onHostFailure(const QString& reason);

    /**
     * @brief 把宿主进程的输出按行转写到日志分类。
     * @param data 本次读到的字节。
     * @param stdErr true 表示来自 stderr（按 warning 记）。
     */
    void logProcessOutput(const QByteArray& data, bool stdErr);

    /**
     * @brief 宿主可执行文件的默认路径。
     * @return dock 同目录下的 `my_dock_widgets`（Windows 带 `.exe`）绝对路径。
     */
    static QString defaultHostExecutablePath()
    {
        QString name = widgetHostExecutableBaseName();
#ifdef Q_OS_WIN
        name += QStringLiteral(".exe");
#endif
        return QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(name);
    }

    /**
     * @brief 保证管道监听已就绪（`removeServer()` 后 `listen()`）。
     * @param error 失败时写入原因。
     * @return 已就绪（含本来就在监听）返回 true。
     */
    bool ensureListening(QString* error);

    /**
     * @brief 拉起宿主进程：生成令牌、写环境变量、启动进程并开始握手计时。
     * @return 成功发起启动返回 true；宿主程序缺失等失败返回 false（已发 `hostError`）。
     */
    bool launchHost();

    /// @brief 收下待处理的连接；第二个及以后的连接直接关闭，防止其他进程抢占。
    void onNewConnection();

    /**
     * @brief 握手通过：记类型、切 `Ready`、启动心跳并发 `hostReady()`。
     * @param hostPid 宿主上报的 pid（只用于日志，实际进程句柄由本类持有）。
     * @param widgetTypes 宿主声明支持的实例类型名。
     */
    void onHandshakeSucceeded(qint32 hostPid, const QStringList& widgetTypes);

    /**
     * @brief 成功响应按方法分发：`widget.list` / `widget.add` / `widget.configure`。
     * @param method 对应请求的方法。
     * @param requestParams 原请求参数（`widget.add` 回读 type、`widget.configure` 回读 id）。
     * @param result 响应结果。
     */
    void onChannelResponse(WidgetMethod method, const QJsonObject& requestParams,
                           const QJsonValue& result);

    /**
     * @brief 宿主事件转信号：`widget.changed` / `widget.quarantined` / `host.error`。
     * @param method 事件方法。
     * @param params 事件参数。
     */
    void onChannelEvent(WidgetMethod method, const QJsonObject& params);

    /**
     * @brief 请求失败转 `commandFailed()`（错误码与说明原样透传）。
     * @param method 请求方法。
     * @param errorCode 错误码。
     * @param message 可读说明。
     */
    void onChannelRequestFailed(WidgetMethod method, const QString& errorCode,
                                const QString& message);

    /**
     * @brief 按协议错误结束宿主（断开、`kill()`，由进程退出逻辑计入崩溃）。
     * @param reason 可读原因，写日志。
     */
    void failProtocol(const QString& reason);

    /// @brief 结束宿主进程（`kill()`），不改变状态：退出由 `onProcessFinished()` 收尾。
    void stopHostProcess();

    /**
     * @brief 进程退出的统一收尾：正常关闭 → `Stopped`；异常退出 → 记崩溃并排重启或放弃。
     * @param exitCode 退出码。
     * @param exitStatus 退出方式。
     */
    void onProcessFinished(qint32 exitCode, QProcess::ExitStatus exitStatus);

    /// @brief 关闭连接相关的全部定时器并断开套接字（不动进程）。
    void teardownConnection();

    /**
     * @brief 从 `widget.changed` / `widget.list` 的 `instances` 数组解析实例列表。
     * @param params 含 `instances` 的参数对象。
     * @return 解析成功的实例；非法条目被跳过（与 `WidgetStore::load()` 的宽容度一致）。
     * @note 放在头文件里是因为它只是协议形状的搬运，没有状态。
     */
    static QList<WidgetInstance> instancesFromParams(const QJsonObject& params)
    {
        QList<WidgetInstance> result;
        const QJsonValue value = params.value(QStringLiteral("instances"));
        if (!value.isArray())
        {
            return result;
        }
        const QJsonArray array = value.toArray();
        result.reserve(array.size());
        for (const QJsonValue& entry : array)
        {
            if (!entry.isObject())
            {
                continue;
            }
            WidgetInstance instance;
            if (!WidgetInstance::fromJson(entry.toObject(), &instance))
            {
                qCWarning(lcHostSupervisor) << "dropping invalid widget instance";
                continue;
            }
            result.append(instance);
        }
        return result;
    }

    Options m_options;                        ///< 运行参数（含用例注入的小值）
    QLocalServer* m_server{nullptr};          ///< 管道监听；随本对象析构
    HostProtocolChannel* m_channel{nullptr};  ///< 协议通道（分帧 / 握手 / 请求表 / 心跳）
    QProcess* m_process{nullptr};             ///< 宿主进程；随本对象析构
    QTimer* m_handshakeTimer{nullptr};        ///< 握手超时
    QTimer* m_backoffTimer{nullptr};          ///< 退避重启
    QTimer* m_shutdownTimer{nullptr};         ///< 正常退出等待
    HostRestartPolicy m_policy;               ///< 退避与崩溃预算（见 HostRestartPolicy）
    QList<WidgetInstance> m_instances;        ///< 最近一次全量实例列表
    QString m_token;                          ///< 本次拉起的令牌（128 位十六进制）
    QString m_pipeName;                       ///< 实际管道名
    QStringList m_hostWidgetTypes;            ///< 宿主声明的实例类型

    HostState m_state{HostState::Stopped};  ///< 当前状态
    bool m_shuttingDown{false};             ///< 是否处于正常关闭流程
    bool m_restartPending{false};           ///< 是否已有排队中的重启
};

/**
 * @brief 把状态转成可读文本。
 * @param state 状态。
 * @return 形如 `ready` 的小写英文短名，只用于日志与用例断言。
 */
inline QString hostStateName(HostSupervisor::HostState state)
{
    switch (state)
    {
        case HostSupervisor::HostState::Stopped:
            return QStringLiteral("stopped");
        case HostSupervisor::HostState::Starting:
            return QStringLiteral("starting");
        case HostSupervisor::HostState::Ready:
            return QStringLiteral("ready");
        case HostSupervisor::HostState::Restarting:
            return QStringLiteral("restarting");
        case HostSupervisor::HostState::GaveUp:
            return QStringLiteral("gaveUp");
    }
    return QStringLiteral("unknown");
}
}  // namespace my_dock::widgets
