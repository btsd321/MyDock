/**
 * @file   WidgetHostSupervisor.hpp
 * @brief  dock 侧的小部件宿主监督者：组合 `ipc::ProcessSupervisor`，只负责小部件命令与信号。
 *
 * @details
 * 拉起、令牌、管道监听、握手校验、心跳、退避重启与正常关闭都由 `ipc::ProcessSupervisor`
 * 完成（契约 [docs/ipc.md]）。本类把它配成小部件协议（契约 [docs/widget-host.md]）：
 * - 宿主程序是 dock 同目录的 `my_dock_widgets.exe`，令牌写入 `MYDOCK_WIDGET_TOKEN`，
 *   管道名 `my_dock-widgets-<用户名>-<会话号>`（与宿主侧共用 `widgetHostPipeName()`）；
 * - 命令入口（`widget.*` / `host.setSkin`）转成请求，成功响应按方法分发到信号，失败的
 *   响应与超时走 `commandFailed()`，不会静默吞掉；
 * - 宿主事件 `widget.changed` / `widget.quarantined` / `host.error` 转成信号；
 * - 用户可见文本（`hostError()` 与失败说明）使用小部件的措辞。
 *
 * @note
 * - **不读 `widgets.json`**：实例状态一律来自 `widget.list` 的响应与 `widget.changed` 事件，
 *   本类只缓存最近一次全量列表供 UI 取用。
 * - `*` 的取反语义由调用方（dock UI）决定：这里只提供 `setAllVisible(bool)`。
 * - 信号里的 `QList<WidgetInstance>` 按 GUI 线程直连使用；如需跨线程队列连接，调用方要
 *   自己 `qRegisterMetaType`。
 *
 * @warning `start()` 之后必须由调用方在 dock 退出前调 `shutdownHost()`：仅靠析构会强制
 *          结束宿主，丢掉待落盘的实例数据。
 */

#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QLoggingCategory>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "ipc/ProcessSupervisor.hpp"
#include "widgets/host/WidgetProtocol.hpp"
#include "widgets/host/WidgetTypes.hpp"

namespace my_dock::widgets
{
/// 监督者的日志分类 `mydock.widgets.host`（定义在 WidgetHostSupervisor.cpp）。
Q_DECLARE_LOGGING_CATEGORY(lcHostSupervisor)

/// 宿主可执行文件名（不含扩展名）：与 dock 同目录。
inline QString widgetHostExecutableBaseName()
{
    return QStringLiteral("my_dock_widgets");
}

/// 请求响应超时（毫秒）：这么久没有响应记一次超时并结束宿主。
inline constexpr qint32 kHostRequestTimeoutMs = ipc::kDefaultRequestTimeoutMs;

/// 正常退出等待（毫秒）：`host.shutdown` 发出后这么久宿主还没退出就 `kill()`。
inline constexpr qint32 kHostShutdownTimeoutMs = ipc::kDefaultShutdownTimeoutMs;

/// 退避起始间隔（毫秒）：1 秒起步。
inline constexpr qint32 kHostBackoffBaseMs = ipc::kDefaultBackoffBaseMs;

/// 退避上限（毫秒）：16 秒封顶。
inline constexpr qint32 kHostBackoffMaxMs = ipc::kDefaultBackoffMaxMs;

/// 崩溃预算窗口（毫秒）：10 分钟。
inline constexpr qint32 kHostCrashBudgetWindowMs = ipc::kDefaultCrashBudgetWindowMs;

/// 崩溃预算次数：窗口内崩溃**超过**这个次数即停止重启（即第 6 次）。
inline constexpr qint32 kHostCrashBudgetCount = ipc::kDefaultCrashBudgetCount;

/// 令牌字节数：128 位。
inline constexpr qint32 kHostTokenBytes = ipc::kDefaultTokenBytes;

struct WidgetHostSupervisorTestApi;  ///< 用例专用入口（tests/support/widgets/host/）

/**
 * @brief 宿主监督者：dock 侧唯一的宿主生命周期与命令入口。
 *
 * @details 状态机与 `ipc::ProcessSupervisor` 一致（`HostState` 与 `State` 一一对应）：
 * ```
 * Stopped --start()--> Starting --host.hello ok--> Ready
 * Starting/Ready --失败且预算未耗尽--> Restarting --退避到期--> Starting
 * Starting/Ready --失败且预算耗尽----> GaveUp（终态，重启 dock 才恢复）
 * Stopped/Restarting --监听失败或宿主程序缺失--> GaveUp（不记崩溃、不查预算）
 * Starting/Ready --shutdownHost() 后进程退出--> Stopped
 * ```
 */
class WidgetHostSupervisor final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 监督者的运行状态。
     *
     * @note `GaveUp` 是终态：崩溃次数超过预算后不再重启，dock 会清掉实例缓存；
     *       恢复只能通过重启 dock。
     */
    enum class HostState : qint32
    {
        Stopped = 0,     ///< 没有运行，也没有待执行的重启（初始状态、正常关闭后）
        Starting = 1,    ///< 已拉起进程，等待连接与 `host.hello`
        Ready = 2,       ///< 握手完成，可以收发命令
        Restarting = 3,  ///< 崩溃后等待退避定时器到期
        GaveUp = 4       ///< 崩溃超预算或宿主不可用，已停止重启（终态，重启 dock 才恢复）
    };
    Q_ENUM(HostState)

    /**
     * @brief 可注入的运行参数。
     *
     * @note 生产代码用 `WidgetHostSupervisor(QObject*)`（全部取上面的常量）；用例用带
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
    explicit WidgetHostSupervisor(QObject* parent = nullptr);

    /**
     * @brief 析构监督者：宿主还活着时会被强制结束。
     * @note 销毁内部的 `ipc::ProcessSupervisor` 会 `kill()` 仍在运行的宿主进程并等它退出，
     *       不经过 `host.shutdown`，宿主没有落盘机会——这是「不留孤儿进程」的兜底，
     *       正常退出应先用 `shutdownHost()`（发 `host.shutdown`，超时才 kill）。
     *       结束过程中状态变化仍会经 `hostStateChanged()` 发出，因此本对象在信号转发
     *       再次进入时仍然是完整的。
     */
    ~WidgetHostSupervisor() override;

    Q_DISABLE_COPY(WidgetHostSupervisor)

    // ---- 生命周期 ----

    /**
     * @brief 启动宿主：监听管道、生成令牌、拉起进程。
     * @note 幂等：已在运行、正在退避或已放弃重启时调用不会重复拉起（`GaveUp` 是终态）。
     *       监听失败或宿主程序缺失时发 `hostError()` 并进入 `GaveUp`。
     */
    void start();

    /**
     * @brief 正常关闭宿主：发 `host.shutdown`，`shutdownTimeoutMs` 内未退出就 `kill()`。
     * @note 异步：本函数立即返回，状态在进程真正退出后变成 `Stopped`；关闭期间不会重启。
     *       析构时若宿主仍在运行，会强制结束（不允许留下孤儿进程）。
     */
    void shutdownHost();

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
    void hostStateChanged(my_dock::widgets::WidgetHostSupervisor::HostState state);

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
     * @brief 宿主上报的错误：`host.error` 事件，或监督者自身的不可用 / 停止重启通知。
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
     * @param errorCode 错误码，取自 `ipc::ProtocolChannel::requestFailed()`，可能是：
     *        `not_ready`（宿主未握手）、`io`（写管道失败）、`disconnected`（管道断开）、
     *        `timeout`（响应超时），或宿主错误响应里的协议错误码（`unknown_type` 等）。
     * @param message 可读说明，可直接展示给用户。
     * @note 定时器与套接字都不做静默丢弃：调用方一定能看到失败；`method` 与 `errorCode`
     *       合起来才是判据，不要只按错误码假设「命令已送达宿主」。
     */
    void commandFailed(QString method, QString errorCode, QString message);

private:
#ifdef MYDOCK_TESTING
    // 注入参数的构造函数只给用例用：入口收在 WidgetHostSupervisorTestApi（tests/support），
    // 生产目标没有 MYDOCK_TESTING，连这个构造函数都不存在。
    friend struct WidgetHostSupervisorTestApi;

    /**
     * @brief 用注入参数构造（只给用例用，经 `WidgetHostSupervisorTestApi::create()`）。
     * @param options 运行参数，按值保存。
     * @param parent 可选的 QObject 父对象。
     */
    explicit WidgetHostSupervisor(const Options& options, QObject* parent = nullptr);
#endif

    /**
     * @brief 按小部件参数建通用监督者并接线（两个构造函数共用）。
     */
    void initialize();

    /**
     * @brief 把小部件运行参数换成通用监督者参数。
     * @return 通用参数：方法表、令牌变量、文本与超时都已填好。
     */
    ipc::ProcessSupervisor::Options supervisorOptions() const;

    /**
     * @brief 握手通过：记类型并发 `hostReady()`。
     * @param peerPid 宿主上报的 pid。
     * @param helloParams `host.hello` 的完整参数。
     */
    void onReady(qint32 peerPid, const QJsonObject& helloParams);

    /**
     * @brief 成功响应按方法分发：`widget.list` / `widget.add` / `widget.configure`。
     * @param method 对应请求的方法名。
     * @param requestParams 原请求参数（`widget.add` 回读 type、`widget.configure` 回读 id）。
     * @param result 响应结果。
     */
    void onResponse(const QString& method, const QJsonObject& requestParams,
                    const QJsonValue& result);

    /**
     * @brief 宿主事件转信号：`widget.changed` / `widget.quarantined` / `host.error`。
     * @param method 事件方法名。
     * @param params 事件参数。
     */
    void onEvent(const QString& method, const QJsonObject& params);

    /**
     * @brief 发一条带超时的命令。
     * @param method 方法。
     * @param params 参数。
     */
    void sendCommand(WidgetMethod method, const QJsonObject& params = {});

    /**
     * @brief 从 `widget.changed` / `widget.list` 的 `instances` 数组解析实例列表。
     * @param params 含 `instances` 的参数对象。
     * @return 解析成功的实例；非法条目被跳过（与 `WidgetStore::load()` 的宽容度一致）。
     */
    static QList<WidgetInstance> instancesFromParams(const QJsonObject& params);

    Options m_options;                              ///< 运行参数（含用例注入的小值）
    ipc::ProcessSupervisor* m_supervisor{nullptr};  ///< 通用进程监督者；本对象的子对象
    QList<WidgetInstance> m_instances;              ///< 最近一次全量实例列表
    QStringList m_hostWidgetTypes;                  ///< 宿主声明的实例类型
};

/**
 * @brief 把状态转成可读文本。
 * @param state 状态。
 * @return 形如 `ready` 的小写英文短名，只用于日志与用例断言。
 */
inline QString hostStateName(WidgetHostSupervisor::HostState state)
{
    switch (state)
    {
        case WidgetHostSupervisor::HostState::Stopped:
            return QStringLiteral("stopped");
        case WidgetHostSupervisor::HostState::Starting:
            return QStringLiteral("starting");
        case WidgetHostSupervisor::HostState::Ready:
            return QStringLiteral("ready");
        case WidgetHostSupervisor::HostState::Restarting:
            return QStringLiteral("restarting");
        case WidgetHostSupervisor::HostState::GaveUp:
            return QStringLiteral("gaveUp");
    }
    return QStringLiteral("unknown");
}
}  // namespace my_dock::widgets
