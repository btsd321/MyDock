/**
 * @file   WallpaperHostSupervisor.cpp
 * @brief  dock 侧壁纸辅助进程监督者的实现：通用监督参数映射、命令转发与事件解码。
 *
 * @details
 * 进程、管道、握手、心跳与重启全部由 `ipc::ProcessSupervisor` 处理；本文件只做三件事：
 * - 把壁纸方法表、令牌变量与用户可见文本填进通用参数；
 * - 把命令入口转成线上请求；
 * - 把通用监督者的信号翻译成壁纸信号（就绪、首帧、帧就绪、错误、放弃、命令失败）。
 * 宿主事件的参数是不可信输入：必需字段类型不符的事件只记日志、不转发；
 * `wallpaper.frameReady` 的序号只是提示（缺失 / 非法时按 0 转发），不影响取帧。
 */
#include <QJsonValue>
#include <QLoggingCategory>
#include <QtGlobal>
#include <cmath>

#include "ipc/ProcessSupervisor.hpp"
#include "wallpaper/client/WallpaperHostSupervisor.hpp"
#include "wallpaper/client/WallpaperIpc.hpp"

namespace my_dock::wallpaper
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcHostSupervisor, "mydock.wallpaper.client")

/// 事件里字符串字段的最大字符数：超出截断，防止对端用超长文本撑大日志与信号参数。
constexpr qint32 kMaxEventTextChars = 512;

/// JSON 数字（double）能精确表示的最大整数 2^53：帧序号超出它就无法无损转换。
constexpr double kMaxExactJsonInteger = 9007199254740992.0;
}  // namespace

WallpaperHostSupervisor::WallpaperHostSupervisor(QObject* parent)
    : WallpaperHostSupervisor(Options{}, parent)
{
}

WallpaperHostSupervisor::WallpaperHostSupervisor(const Options& options, QObject* parent)
    : WallpaperHostLink(parent), m_options(options)
{
    m_supervisor = new ipc::ProcessSupervisor(supervisorOptions(), this);
    connect(m_supervisor, &ipc::ProcessSupervisor::stateChanged, this,
            [this](ipc::ProcessSupervisor::State state)
            {
                if (state == ipc::ProcessSupervisor::State::GaveUp)
                {
                    // processError 先于状态切换发出，此时 m_lastError 已是放弃的原因
                    emit gaveUp(m_lastError);
                }
            });
    connect(m_supervisor, &ipc::ProcessSupervisor::ready, this,
            [this](qint32 peerPid, const QJsonObject& helloParams)
            {
                Q_UNUSED(helloParams)
                qCInfo(lcHostSupervisor) << "wallpaper host ready, pid" << peerPid;
                emit ready();
            });
    connect(m_supervisor, &ipc::ProcessSupervisor::processError, this,
            [this](const QString& message)
            {
                m_lastError = message;
                qCWarning(lcHostSupervisor).noquote() << message;
            });
    connect(m_supervisor, &ipc::ProcessSupervisor::requestFailed, this,
            &WallpaperHostLink::requestFailed);
    connect(m_supervisor, &ipc::ProcessSupervisor::eventReceived, this,
            &WallpaperHostSupervisor::onEvent);
}

WallpaperHostSupervisor::~WallpaperHostSupervisor()
{
    // 先摘掉全部连接再销毁通用监督者：它析构时会 kill + waitForFinished，可能同步投递
    // stateChanged；本对象已经在析构里，不能让 lambda 再 emit gaveUp() 出去
    QObject::disconnect(m_supervisor, nullptr, this, nullptr);
    // 再销毁通用监督者：它析构时强制结束仍在运行的辅助进程
    delete m_supervisor;
    m_supervisor = nullptr;
}

ipc::ProcessSupervisor::Options WallpaperHostSupervisor::supervisorOptions() const
{
    ipc::ProcessSupervisor::Options options;
    options.executablePath =
        m_options.executablePath.isEmpty()
            ? ipc::ProcessSupervisor::siblingExecutablePath(wallpaperHostExecutableBaseName())
            : m_options.executablePath;
    options.pipeName = m_options.pipeName.isEmpty() ? wallpaperHostPipeName() : m_options.pipeName;
    options.tokenEnvironmentVariable = wallpaperTokenEnvironmentVariable();
    options.handshakeTimeoutMs = m_options.handshakeTimeoutMs;
    options.shutdownTimeoutMs = m_options.shutdownTimeoutMs;
    options.backoffBaseMs = m_options.backoffBaseMs;
    options.backoffMaxMs = m_options.backoffMaxMs;
    options.crashBudgetWindowMs = m_options.crashBudgetWindowMs;
    options.crashBudgetCount = m_options.crashBudgetCount;

    ipc::ProtocolChannel::Options& channel = options.channel;
    channel.codec = wallpaperCodecOptions();
    channel.helloMethod = wallpaperHelloMethod();
    channel.pingMethod = wallpaperPingMethod();
    channel.shutdownMethod = wallpaperShutdownMethod();
    channel.inboundEvents = wallpaperHostEventNames();
    channel.outboundMethods = wallpaperDockToHostMethodNames();
    channel.notReadyMessage = QStringLiteral("壁纸辅助进程未运行");
    channel.timeoutMessage = QStringLiteral("壁纸辅助进程没有响应（超时）");
    channel.peerLabel = QStringLiteral("辅助进程");
    channel.selfLabel = QStringLiteral("dock");
    channel.requestTimeoutMs = m_options.requestTimeoutMs;

    ipc::ProcessSupervisor::Texts& texts = options.texts;
    texts.listenFailed = QStringLiteral("无法监听壁纸管道：%1");
    texts.executableMissing = QStringLiteral("找不到壁纸辅助进程程序：%1");
    texts.heartbeatLost = QStringLiteral("壁纸辅助进程无响应，正在重启");
    texts.gaveUp = QStringLiteral("%1，已停止重启");
    texts.startFailed = QStringLiteral("壁纸辅助进程启动失败");
    texts.crashed = QStringLiteral("壁纸辅助进程反复崩溃");
    texts.disconnected = QStringLiteral("壁纸辅助进程连接断开");
    texts.closed = QStringLiteral("壁纸辅助进程已关闭");
    texts.exited = QStringLiteral("壁纸辅助进程已退出");
    texts.handshakeTimeout = QStringLiteral("辅助进程 %1 ms 内没有完成握手");
    texts.heartbeatTimeouts = QStringLiteral("辅助进程连续 %1 次心跳超时");
    return options;
}

void WallpaperHostSupervisor::ensureStarted()
{
    // 只在 Stopped 时拉起：Starting / Ready / Restarting 已在处理，GaveUp 是终态
    if (m_supervisor->state() == ipc::ProcessSupervisor::State::Stopped)
    {
        m_supervisor->start();
    }
}

void WallpaperHostSupervisor::shutdown()
{
    m_supervisor->shutdown();
}

bool WallpaperHostSupervisor::isReady() const
{
    return m_supervisor->state() == ipc::ProcessSupervisor::State::Ready;
}

bool WallpaperHostSupervisor::hasGivenUp() const
{
    return m_supervisor->state() == ipc::ProcessSupervisor::State::GaveUp;
}

QString WallpaperHostSupervisor::lastError() const
{
    return m_lastError;
}

void WallpaperHostSupervisor::sendRequest(WallpaperMethod method, const QJsonObject& params)
{
    m_supervisor->sendRequest(wallpaperMethodName(method), params);
}

void WallpaperHostSupervisor::onEvent(const QString& method, const QJsonObject& params)
{
    WallpaperMethod parsed = WallpaperMethod::Close;
    if (!wallpaperMethodFromName(method, &parsed))
    {
        qCDebug(lcHostSupervisor) << "unknown event ignored:" << method;
        return;
    }
    if (parsed == WallpaperMethod::FirstFrame)
    {
        const QJsonValue animated = params.value(kParamAnimated);
        if (!animated.isBool())
        {
            qCWarning(lcHostSupervisor) << "firstFrame ignored: animated is not a bool";
            return;
        }
        const QJsonValue backend = params.value(kParamBackend);
        emit firstFrame(animated.toBool(), backend.isString()
                                               ? backend.toString().left(kMaxEventTextChars)
                                               : QString());
        return;
    }
    if (parsed == WallpaperMethod::FrameReady)
    {
        // 序号只是给上层做「是否比已画的更新」判断的提示，缺了也能工作（dock 会取最新帧）。
        // 事件参数是不可信输入：只接受能安全转成 quint64 的有限整数，其余按「未知」处理，
        // 避免负数 / 超范围 double 转整数的未定义行为
        quint64 sequence = 0;
        const QJsonValue rawSequence = params.value(kParamSequence);
        if (rawSequence.isDouble())
        {
            const double value = rawSequence.toDouble();
            // 与 readInteger() 一致：只接受整数值，不把 12.9 静默截断成 12
            if (std::isfinite(value) && value >= 0.0 && value <= kMaxExactJsonInteger &&
                std::floor(value) == value)
            {
                sequence = static_cast<quint64>(value);
            }
        }
        emit frameReady(sequence);
        return;
    }
    if (parsed == WallpaperMethod::TextureHandles)
    {
        QSize frameSize;
        QStringList handles;
        if (!wallpaperTextureHandlesFromPayload(params, &frameSize, &handles))
        {
            qCWarning(lcHostSupervisor) << "textureHandles event ignored: invalid payload";
            return;
        }
        // 环代号与句柄是配套的：非法值（小数 / 负数 / 超出范围）不能当成 0 继续用，
        // 否则 dock 会把句柄记在一个永远对不上的代号上（toInt() 对这类输入返回默认值 0，
        // 看上去像合法代号，因此不能拿它校验）
        qint32 generation = 0;
        if (!wallpaperJsonInt(params.value(kParamTextureGeneration), &generation) || generation < 0)
        {
            qCWarning(lcHostSupervisor) << "textureHandles event ignored: invalid generation";
            return;
        }
        emit textureHandles(frameSize, handles, generation);
        return;
    }
    if (parsed == WallpaperMethod::FrameTexture)
    {
        qint32 index = -1;
        qint32 generation = 0;
        if (!wallpaperFrameTextureFromPayload(params, &index, &generation))
        {
            return;
        }
        emit frameTexture(index, generation);
        return;
    }
    if (parsed == WallpaperMethod::Error)
    {
        const QJsonValue code = params.value(kParamCode);
        if (!code.isString())
        {
            qCWarning(lcHostSupervisor) << "error event ignored: code is not a string";
            return;
        }
        const QJsonValue message = params.value(kParamMessage);
        // 缺省按不可恢复处理：宁可回退到下一级来源，也不让背景停在没有帧的状态
        const QJsonValue fatal = params.value(kParamFatal);
        emit hostError(code.toString().left(kMaxEventTextChars),
                       message.isString() ? message.toString().left(kMaxEventTextChars) : QString(),
                       fatal.isBool() ? fatal.toBool() : true);
        return;
    }
    qCDebug(lcHostSupervisor) << "unexpected event direction:" << method;
}
}  // namespace my_dock::wallpaper
