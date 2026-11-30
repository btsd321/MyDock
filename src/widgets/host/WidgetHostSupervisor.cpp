/**
 * @file   WidgetHostSupervisor.cpp
 * @brief  dock 侧小部件宿主监督者的实现：通用监督参数映射、命令转发与响应 / 事件分发。
 *
 * @details
 * 进程、管道、握手、心跳与重启全部由 `ipc::ProcessSupervisor` 处理；本文件只做三件事：
 * - 把小部件方法表、令牌变量与用户可见文本填进通用参数；
 * - 把命令入口转成线上请求；
 * - 把通用监督者的信号翻译成小部件信号（状态、就绪、实例列表、隔离、错误、命令失败）。
 *
 * @warning 不要在 `hostStateChanged` 的槽里同步调 `shutdownHost()`：那会在进程退出的
 *          信号处理中再次改写状态机。
 */
#include <QJsonArray>
#include <QJsonValue>
#include <QtGlobal>

#include "ipc/ProcessSupervisor.hpp"
#include "widgets/host/WidgetHostConnection.hpp"
#include "widgets/host/WidgetHostSupervisor.hpp"

namespace my_dock::widgets
{
// 头文件用 Q_DECLARE_LOGGING_CATEGORY 声明它，因此必须定义在同一个命名空间里
Q_LOGGING_CATEGORY(lcHostSupervisor, "mydock.widgets.host")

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
 * @brief 通用监督状态映射到小部件宿主状态。
 * @param state 通用状态。
 * @return 取值一一对应的小部件状态。
 */
WidgetHostSupervisor::HostState hostStateFrom(ipc::ProcessSupervisor::State state)
{
    switch (state)
    {
        case ipc::ProcessSupervisor::State::Stopped:
            return WidgetHostSupervisor::HostState::Stopped;
        case ipc::ProcessSupervisor::State::Starting:
            return WidgetHostSupervisor::HostState::Starting;
        case ipc::ProcessSupervisor::State::Ready:
            return WidgetHostSupervisor::HostState::Ready;
        case ipc::ProcessSupervisor::State::Restarting:
            return WidgetHostSupervisor::HostState::Restarting;
        case ipc::ProcessSupervisor::State::GaveUp:
            return WidgetHostSupervisor::HostState::GaveUp;
    }
    return WidgetHostSupervisor::HostState::Stopped;
}
}  // namespace

WidgetHostSupervisor::WidgetHostSupervisor(QObject* parent) : QObject(parent)
{
    initialize();
}

#ifdef MYDOCK_TESTING
WidgetHostSupervisor::WidgetHostSupervisor(const Options& options, QObject* parent)
    : QObject(parent), m_options(options)
{
    initialize();
}
#endif

WidgetHostSupervisor::~WidgetHostSupervisor()
{
    // 先在本对象仍然完整时销毁通用监督者：它析构时强制结束宿主，期间发出的状态信号
    // 还要能被本类正常转发
    delete m_supervisor;
    m_supervisor = nullptr;
}

ipc::ProcessSupervisor::Options WidgetHostSupervisor::supervisorOptions() const
{
    ipc::ProcessSupervisor::Options options;
    options.executablePath =
        m_options.hostExecutablePath.isEmpty()
            ? ipc::ProcessSupervisor::siblingExecutablePath(widgetHostExecutableBaseName())
            : m_options.hostExecutablePath;
    options.pipeName = m_options.pipeName.isEmpty() ? widgetHostPipeName() : m_options.pipeName;
    options.tokenEnvironmentVariable = tokenEnvironmentVariable();
    options.tokenBytes = kHostTokenBytes;
    options.handshakeTimeoutMs = m_options.handshakeTimeoutMs;
    options.shutdownTimeoutMs = m_options.shutdownTimeoutMs;
    options.backoffBaseMs = m_options.backoffBaseMs;
    options.backoffMaxMs = m_options.backoffMaxMs;
    options.crashBudgetWindowMs = m_options.crashBudgetWindowMs;
    options.crashBudgetCount = m_options.crashBudgetCount;

    ipc::ProtocolChannel::Options& channel = options.channel;
    channel.codec = widgetCodecOptions();
    channel.helloMethod = methodName(WidgetMethod::HostHello);
    channel.pingMethod = methodName(WidgetMethod::HostPing);
    channel.shutdownMethod = methodName(WidgetMethod::HostShutdown);
    channel.inboundEvents = hostEventNames();
    channel.outboundMethods = dockToHostMethodNames();
    channel.notReadyMessage = QStringLiteral("小部件宿主未运行");
    channel.timeoutMessage = QStringLiteral("小部件宿主没有响应（超时）");
    channel.peerLabel = QStringLiteral("宿主");
    channel.selfLabel = QStringLiteral("dock");
    channel.requestTimeoutMs = m_options.requestTimeoutMs;
    channel.pingIntervalMs = m_options.pingIntervalMs;
    channel.pingTimeoutMs = m_options.pingTimeoutMs;
    channel.maxPingTimeouts = m_options.maxPingTimeouts;

    ipc::ProcessSupervisor::Texts& texts = options.texts;
    texts.listenFailed = QStringLiteral("无法监听小部件管道：%1");
    texts.executableMissing = QStringLiteral("找不到小部件宿主程序：%1");
    texts.heartbeatLost = QStringLiteral("小部件宿主无响应，正在重启");
    texts.gaveUp = QStringLiteral("%1，已停止重启");
    texts.startFailed = QStringLiteral("小部件宿主启动失败");
    texts.crashed = QStringLiteral("小部件宿主反复崩溃");
    texts.disconnected = QStringLiteral("小部件宿主连接断开");
    texts.closed = QStringLiteral("小部件宿主已关闭");
    texts.exited = QStringLiteral("小部件宿主已退出");
    texts.handshakeTimeout = QStringLiteral("宿主 %1 ms 内没有完成握手");
    texts.heartbeatTimeouts = QStringLiteral("宿主连续 %1 次心跳超时");
    return options;
}

void WidgetHostSupervisor::initialize()
{
    m_supervisor = new ipc::ProcessSupervisor(supervisorOptions(), this);
    connect(m_supervisor, &ipc::ProcessSupervisor::stateChanged, this,
            [this](ipc::ProcessSupervisor::State state)
            {
                emit hostStateChanged(hostStateFrom(state));
            });
    connect(m_supervisor, &ipc::ProcessSupervisor::ready, this, &WidgetHostSupervisor::onReady);
    connect(m_supervisor, &ipc::ProcessSupervisor::processError, this,
            &WidgetHostSupervisor::hostError);
    connect(m_supervisor, &ipc::ProcessSupervisor::requestFailed, this,
            &WidgetHostSupervisor::commandFailed);
    connect(m_supervisor, &ipc::ProcessSupervisor::responseReceived, this,
            &WidgetHostSupervisor::onResponse);
    connect(m_supervisor, &ipc::ProcessSupervisor::eventReceived, this,
            &WidgetHostSupervisor::onEvent);
}

// ---- 生命周期 ----

void WidgetHostSupervisor::start()
{
    m_supervisor->start();
}

void WidgetHostSupervisor::shutdownHost()
{
    m_supervisor->shutdown();
}

WidgetHostSupervisor::HostState WidgetHostSupervisor::state() const
{
    return hostStateFrom(m_supervisor->state());
}

bool WidgetHostSupervisor::isHostRunning() const
{
    return m_supervisor->isRunning();
}

qint64 WidgetHostSupervisor::hostProcessId() const
{
    return m_supervisor->processId();
}

QString WidgetHostSupervisor::pipeName() const
{
    return m_supervisor->pipeName();
}

QStringList WidgetHostSupervisor::hostWidgetTypes() const
{
    return m_hostWidgetTypes;
}

QList<WidgetInstance> WidgetHostSupervisor::instances() const
{
    return m_instances;
}

// ---- 命令入口 ----

void WidgetHostSupervisor::sendCommand(WidgetMethod method, const QJsonObject& params)
{
    m_supervisor->sendRequest(methodName(method), params);
}

void WidgetHostSupervisor::widgetAdd(WidgetType type)
{
    QJsonObject params;
    params.insert(QStringLiteral("type"), widgetTypeName(type));
    sendCommand(WidgetMethod::WidgetAdd, params);
}

void WidgetHostSupervisor::widgetRemove(const QString& instanceId)
{
    QJsonObject params;
    params.insert(QStringLiteral("instanceId"), instanceId);
    sendCommand(WidgetMethod::WidgetRemove, params);
}

void WidgetHostSupervisor::widgetSetVisible(const QString& instanceId, bool visible)
{
    QJsonObject params;
    params.insert(QStringLiteral("instanceId"), instanceId);
    params.insert(QStringLiteral("visible"), visible);
    sendCommand(WidgetMethod::WidgetSetVisible, params);
}

void WidgetHostSupervisor::setAllVisible(bool visible)
{
    widgetSetVisible(QStringLiteral("*"), visible);
}

void WidgetHostSupervisor::widgetConfigure(const QString& instanceId, const QJsonObject& settings)
{
    QJsonObject params;
    params.insert(QStringLiteral("instanceId"), instanceId);
    params.insert(QStringLiteral("settings"), settings);
    sendCommand(WidgetMethod::WidgetConfigure, params);
}

void WidgetHostSupervisor::widgetList()
{
    sendCommand(WidgetMethod::WidgetList);
}

void WidgetHostSupervisor::setSkin(const QString& skinId, qint32 cornerRadius, qint32 opacity)
{
    QJsonObject params;
    params.insert(QStringLiteral("id"), skinId);
    // 负数表示「沿用皮肤自己的值」，由宿主判定，这里原样转发
    params.insert(QStringLiteral("cornerRadius"), cornerRadius);
    params.insert(QStringLiteral("opacity"), opacity);
    sendCommand(WidgetMethod::HostSetSkin, params);
}

// ---- 通用监督者回调 ----

void WidgetHostSupervisor::onReady(qint32 peerPid, const QJsonObject& helloParams)
{
    m_hostWidgetTypes = stringListFromJson(helloParams.value(QStringLiteral("widgetTypes")));
    qCInfo(lcHostSupervisor) << "widget host ready, types" << m_hostWidgetTypes;
    emit hostReady(peerPid, m_hostWidgetTypes);
}

void WidgetHostSupervisor::onResponse(const QString& method, const QJsonObject& requestParams,
                                      const QJsonValue& result)
{
    WidgetMethod parsed = WidgetMethod::HostPing;
    if (!parseMethod(method, &parsed))
    {
        return;
    }
    switch (parsed)
    {
        case WidgetMethod::WidgetList:
            m_instances = instancesFromParams(result.toObject());
            emit instancesChanged(m_instances);
            break;
        case WidgetMethod::WidgetAdd:
        {
            WidgetType type = WidgetType::Clock;
            parseWidgetType(requestParams.value(QStringLiteral("type")).toString(), &type);
            const QString instanceId =
                result.toObject().value(QStringLiteral("instanceId")).toString();
            emit widgetAdded(type, instanceId);
            break;
        }
        case WidgetMethod::WidgetConfigure:
            emit widgetConfigured(requestParams.value(QStringLiteral("instanceId")).toString(),
                                  result.toObject().value(QStringLiteral("settings")).toObject());
            break;
        default:
            // 其余命令没有需要回传给 UI 的结果
            break;
    }
}

void WidgetHostSupervisor::onEvent(const QString& method, const QJsonObject& params)
{
    WidgetMethod parsed = WidgetMethod::HostError;
    if (!parseMethod(method, &parsed))
    {
        qCWarning(lcHostSupervisor) << "ignoring unexpected event:" << method;
        return;
    }
    switch (parsed)
    {
        case WidgetMethod::WidgetChanged:
            m_instances = instancesFromParams(params);
            emit instancesChanged(m_instances);
            break;
        case WidgetMethod::WidgetQuarantined:
            emit instanceQuarantined(params.value(QStringLiteral("instanceId")).toString(),
                                     params.value(QStringLiteral("reason")).toString());
            break;
        case WidgetMethod::HostError:
            emit hostError(params.value(QStringLiteral("message")).toString());
            break;
        default:
            qCWarning(lcHostSupervisor) << "ignoring unexpected event:" << method;
            break;
    }
}

QList<WidgetInstance> WidgetHostSupervisor::instancesFromParams(const QJsonObject& params)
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
}  // namespace my_dock::widgets
