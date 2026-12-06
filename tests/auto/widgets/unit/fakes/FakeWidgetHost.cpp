/**
 * @file   FakeWidgetHost.cpp
 * @brief  测试用假宿主的实现：用一个 `QLocalSocket` 扮演客户端并按模式应答。
 *
 * @details
 * 组帧一律走
 * `ipc::FrameCodec`（小部件协议参数），因此假宿主与真实宿主在协议层完全等价；差别只在业务：
 * 假宿主不读 `widgets.json`、不建窗口，只回固定数据。这样 `WidgetHostSupervisor` 的用例
 * 覆盖的是真正的进程边界（崩溃、心跳、握手），不是被 mock 掉的假连接。
 *
 * @note
 * - 日志行格式固定为 `<事件>:<细节>`（如 `recv:host.shutdown`），用例据此断言顺序。
 * - 退出码约定：0 表示正常关闭（收到 `host.shutdown`），1 表示异常（崩溃演练用）。
 *
 * @warning 只有定义了 `MYDOCK_FAKE_HOST_MAIN` 的目标才会编译出 `main`；
 *          用例目标复用本文件里的类，不能带 `main`（否则与 Qt Test 的 main 冲突）。
 */
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonValue>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QStringList>
#include <QTextStream>
#include <QThread>
#include <QtGlobal>
#include <utility>

#include "fakes/FakeWidgetHost.hpp"
#include "ipc/FrameCodec.hpp"
#include "ipc/SessionPipeName.hpp"
#include "widgets/host/WidgetProtocol.hpp"

Q_LOGGING_CATEGORY(lcFakeHost, "mydock.test.fakehost")

namespace my_dock::test
{
namespace widgets = my_dock::widgets;
namespace ipc = my_dock::ipc;

namespace
{
/**
 * @brief 假宿主上报的宿主版本号。
 * @return 固定文本，便于断言日志。
 */
QString fakeHostVersion()
{
    return QStringLiteral("fake-host-1");
}

/**
 * @brief 追加一行日志到文件。
 * @param path 日志文件路径；为空时不写。
 * @param line 内容（不需要换行）。
 * @note 每条都重新打开：假宿主的日志量极小，换来的是崩溃时也不会丢前面的行。
 */
void appendLogLine(const QString& path, const QString& line)
{
    if (path.isEmpty())
    {
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
    {
        qCWarning(lcFakeHost) << "cannot open fake host log:" << path;
        return;
    }
    QTextStream stream(&file);
    stream << line << '\n';
}

/**
 * @brief 造一条 `widget.list` 的固定响应内容。
 * @return `{"instances":[...]}`。
 * @note 字段与 `WidgetInstance` 的落盘形态一致，监督者能原样解析。
 */
QJsonObject fakeInstancesResult()
{
    QJsonObject position;
    position.insert(QStringLiteral("x"), 10);
    position.insert(QStringLiteral("y"), 20);

    QJsonObject settings;
    settings.insert(QStringLiteral("format24h"), true);

    QJsonObject instance;
    instance.insert(QStringLiteral("id"), QStringLiteral("w-fake"));
    instance.insert(QStringLiteral("type"), QStringLiteral("clock"));
    instance.insert(QStringLiteral("screen"), QString());
    instance.insert(QStringLiteral("pos"), position);
    instance.insert(QStringLiteral("scale"), 100);
    instance.insert(QStringLiteral("locked"), false);
    instance.insert(QStringLiteral("visible"), true);
    instance.insert(QStringLiteral("quarantined"), false);
    instance.insert(QStringLiteral("settings"), settings);

    QJsonArray array;
    array.append(instance);

    QJsonObject result;
    result.insert(QStringLiteral("instances"), array);
    return result;
}
}  // namespace

FakeHostMode fakeHostModeFromText(QStringView text)
{
    const QString value = text.toString().trimmed().toLower();
    if (value.isEmpty() || value == QStringLiteral("normal"))
    {
        return FakeHostMode::Normal;
    }
    if (value == QStringLiteral("crash-on-start"))
    {
        return FakeHostMode::CrashOnStart;
    }
    if (value == QStringLiteral("crash-after-hello"))
    {
        return FakeHostMode::CrashAfterHello;
    }
    if (value == QStringLiteral("no-heartbeat"))
    {
        return FakeHostMode::NoHeartbeat;
    }
    if (value == QStringLiteral("bad-token"))
    {
        return FakeHostMode::BadToken;
    }
    if (value == QStringLiteral("bad-protocol"))
    {
        return FakeHostMode::BadProtocol;
    }
    if (value == QStringLiteral("reverse-request"))
    {
        return FakeHostMode::ReverseRequest;
    }
    if (value == QStringLiteral("slow-hello"))
    {
        return FakeHostMode::SlowHello;
    }
    qCWarning(lcFakeHost) << "unknown fake host mode" << value << "falling back to normal";
    return FakeHostMode::Normal;
}

QString fakeHostModeName(FakeHostMode mode)
{
    switch (mode)
    {
        case FakeHostMode::Normal:
            return QStringLiteral("normal");
        case FakeHostMode::CrashOnStart:
            return QStringLiteral("crash-on-start");
        case FakeHostMode::CrashAfterHello:
            return QStringLiteral("crash-after-hello");
        case FakeHostMode::NoHeartbeat:
            return QStringLiteral("no-heartbeat");
        case FakeHostMode::BadToken:
            return QStringLiteral("bad-token");
        case FakeHostMode::BadProtocol:
            return QStringLiteral("bad-protocol");
        case FakeHostMode::ReverseRequest:
            return QStringLiteral("reverse-request");
        case FakeHostMode::SlowHello:
            return QStringLiteral("slow-hello");
    }
    return QStringLiteral("normal");
}

FakeWidgetHost::FakeWidgetHost(Options options)
    : m_options(std::move(options)),
      m_codec(widgets::widgetCodecOptions()),
      m_socket(std::make_unique<QLocalSocket>())
{
    // 令牌由 dock 经环境变量传入（与真实宿主一致）
    const QByteArray tokenName = widgets::tokenEnvironmentVariable().toUtf8();
    m_token = qEnvironmentVariable(tokenName.constData());
    if (m_options.pipeName.isEmpty())
    {
        m_options.pipeName = ipc::sessionScopedPipeName(widgets::widgetHostPipePrefix());
    }

    QObject::connect(m_socket.get(), &QLocalSocket::connected,
                     [this]()
                     {
                         sendHello();
                     });
    QObject::connect(m_socket.get(), &QLocalSocket::readyRead,
                     [this]()
                     {
                         onReadyRead();
                     });
    QObject::connect(m_socket.get(), &QLocalSocket::disconnected,
                     [this]()
                     {
                         log(QStringLiteral("pipe:disconnected"));
                         exitWith(0);
                     });
    QObject::connect(m_socket.get(), &QLocalSocket::errorOccurred,
                     [this](QLocalSocket::LocalSocketError)
                     {
                         log(QStringLiteral("pipe:error"));
                         exitWith(1);
                     });
}

FakeWidgetHost::~FakeWidgetHost()
{
    if (m_socket != nullptr)
    {
        m_socket->disconnect();
        m_socket->abort();
    }
}

void FakeWidgetHost::setExitHandler(std::function<void(qint32)> handler)
{
    m_exitHandler = std::move(handler);
}

bool FakeWidgetHost::start(QString* error)
{
    if (m_token.isEmpty())
    {
        const QString reason = QStringLiteral("fake host has no token");
        qCWarning(lcFakeHost) << reason;
        if (error != nullptr)
        {
            *error = reason;
        }
        return false;
    }
    log(QStringLiteral("mode:%1").arg(fakeHostModeName(m_options.mode)));
    m_socket->connectToServer(m_options.pipeName);
    return true;
}

void FakeWidgetHost::sendHello()
{
    QJsonArray types;
    types.append(QStringLiteral("clock"));
    types.append(QStringLiteral("calendar"));

    QJsonObject params;
    const qint32 protocol = (m_options.mode == FakeHostMode::BadProtocol)
                                ? (widgets::kProtocolVersion + 1)
                                : widgets::kProtocolVersion;
    params.insert(QStringLiteral("protocol"), protocol);
    params.insert(QStringLiteral("token"), (m_options.mode == FakeHostMode::BadToken)
                                               ? QStringLiteral("deadbeef")
                                               : m_token);
    params.insert(QStringLiteral("hostVersion"), fakeHostVersion());
    params.insert(QStringLiteral("pid"), QCoreApplication::applicationPid());
    params.insert(QStringLiteral("widgetTypes"), types);

    m_helloId = 1;
    if (!writeMessage(ipc::FrameCodec::request(
            widgets::methodName(widgets::WidgetMethod::HostHello), m_helloId, params)))
    {
        log(QStringLiteral("hello:write-failed"));
        exitWith(1);
    }
}

void FakeWidgetHost::onReadyRead()
{
    if (m_exited)
    {
        m_socket->readAll();
        return;
    }
    m_receiveBuffer.append(m_socket->readAll());
    while (!m_receiveBuffer.isEmpty())
    {
        ipc::Message message;
        const ipc::FrameCodec::Result result = m_codec.decode(m_receiveBuffer, &message);
        if (result == ipc::FrameCodec::Result::NeedMoreData)
        {
            return;
        }
        if (result != ipc::FrameCodec::Result::Ok)
        {
            log(QStringLiteral("frame:invalid"));
            exitWith(1);
            return;
        }
        dispatch(message);
        if (m_exited)
        {
            return;
        }
    }
}

void FakeWidgetHost::dispatch(const ipc::Message& message)
{
    if (message.type == ipc::MessageType::Response)
    {
        if (message.id != m_helloId)
        {
            log(QStringLiteral("response:unexpected-id"));
            return;
        }
        if (!message.ok)
        {
            log(QStringLiteral("hello:rejected"));
            exitWith(1);
            return;
        }
        m_handshaked = true;
        log(QStringLiteral("hello:ok"));
        if (m_options.mode == FakeHostMode::CrashAfterHello)
        {
            // 握手成功后立刻死掉：模拟「加载完实例就被别人杀掉」
            log(QStringLiteral("crash:after-hello"));
            exitWith(1);
            return;
        }
        if (m_options.mode == FakeHostMode::ReverseRequest)
        {
            // 把 dock→宿主方向的方法当请求发过去：监督者必须断开并结束宿主
            log(QStringLiteral("send:reverse-request"));
            writeMessage(ipc::FrameCodec::request(
                widgets::methodName(widgets::WidgetMethod::WidgetList), 42));
        }
        return;
    }

    if (message.type == ipc::MessageType::Request)
    {
        log(QStringLiteral("recv:%1").arg(message.method));
        answerRequest(message);
        return;
    }
    log(QStringLiteral("event:unexpected"));
}

void FakeWidgetHost::answerRequest(const ipc::Message& message)
{
    widgets::WidgetMethod method = widgets::WidgetMethod::HostPing;
    if (!widgets::parseMethod(message.method, &method))
    {
        writeMessage(ipc::FrameCodec::errorResponse(
            message.id, widgets::errorCodeName(widgets::ErrorCode::UnknownMethod),
            QStringLiteral("fake host")));
        return;
    }

    switch (method)
    {
        case widgets::WidgetMethod::HostPing:
            if (m_options.mode == FakeHostMode::NoHeartbeat)
            {
                // 故意不回：模拟宿主卡死
                log(QStringLiteral("ping:ignored"));
                return;
            }
            writeMessage(ipc::FrameCodec::response(message.id));
            return;
        case widgets::WidgetMethod::HostShutdown:
            // 契约：先落盘再回响应。假宿主没有数据，只记一条日志
            log(QStringLiteral("shutdown:flushed"));
            writeMessage(ipc::FrameCodec::response(message.id));
            exitWith(0);
            return;
        case widgets::WidgetMethod::WidgetList:
            writeMessage(ipc::FrameCodec::response(message.id, fakeInstancesResult()));
            return;
        case widgets::WidgetMethod::WidgetAdd:
        {
            QJsonObject result;
            result.insert(QStringLiteral("instanceId"), QStringLiteral("w-added"));
            writeMessage(ipc::FrameCodec::response(message.id, result));
            return;
        }
        case widgets::WidgetMethod::WidgetConfigure:
        {
            log(QStringLiteral("param:instanceId:%1")
                    .arg(message.params.value(QStringLiteral("instanceId")).toString()));
            QJsonObject result;
            result.insert(QStringLiteral("settings"),
                          message.params.value(QStringLiteral("settings")).toObject());
            writeMessage(ipc::FrameCodec::response(message.id, result));
            return;
        }
        case widgets::WidgetMethod::WidgetSetVisible:
            // 参数原样记日志：用例靠它断言 `"*"` 的全量语义
            log(QStringLiteral("param:instanceId:%1")
                    .arg(message.params.value(QStringLiteral("instanceId")).toString()));
            writeMessage(ipc::FrameCodec::response(message.id));
            return;
        case widgets::WidgetMethod::WidgetRemove:
        case widgets::WidgetMethod::HostSetSkin:
            writeMessage(ipc::FrameCodec::response(message.id));
            return;
        default:
            writeMessage(ipc::FrameCodec::errorResponse(
                message.id, widgets::errorCodeName(widgets::ErrorCode::UnknownMethod),
                QStringLiteral("fake host")));
            return;
    }
}

bool FakeWidgetHost::writeMessage(const ipc::Message& message)
{
    if (m_socket == nullptr || m_socket->state() != QLocalSocket::ConnectedState)
    {
        return false;
    }
    const QByteArray frame = m_codec.encode(message);
    return m_socket->write(frame) == frame.size();
}

void FakeWidgetHost::log(const QString& line)
{
    qCDebug(lcFakeHost).noquote() << line;
    appendLogLine(m_options.logPath, line);
}

void FakeWidgetHost::exitWith(qint32 exitCode)
{
    if (m_exited)
    {
        return;
    }
    m_exited = true;
    if (m_socket != nullptr)
    {
        // 先把已写出的字节推出去，再退出
        m_socket->flush();
    }
    if (m_exitHandler)
    {
        m_exitHandler(exitCode);
        return;
    }
    QCoreApplication::exit(exitCode);
}
}  // namespace my_dock::test

#ifdef MYDOCK_FAKE_HOST_MAIN
/**
 * @brief 假宿主进程入口。
 * @param argc 命令行参数个数。
 * @param argv 命令行参数数组：`argv[1]` 覆盖模式，`argv[2]` 覆盖日志路径。
 * @return 进程退出码：0 正常、1 异常。
 * @note 模式、管道名与日志路径也可以完全由环境变量给出（用例走这条路径）。
 */
int main(int argc, char* argv[])
{
    QString modeText = qEnvironmentVariable("MYDOCK_FAKE_MODE");
    QString logPath = qEnvironmentVariable("MYDOCK_FAKE_LOG");
    if (argc > 1)
    {
        modeText = QString::fromLocal8Bit(argv[1]);
    }
    if (argc > 2)
    {
        logPath = QString::fromLocal8Bit(argv[2]);
    }

    const my_dock::test::FakeHostMode mode = my_dock::test::fakeHostModeFromText(modeText);
    if (mode == my_dock::test::FakeHostMode::CrashOnStart)
    {
        // 启动即崩溃：连 QCoreApplication 都不建，模拟最粗暴的启动失败
        my_dock::test::appendLogLine(logPath, QStringLiteral("crash:on-start"));
        return 1;
    }

    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("my_dock_widgets_fake"));

    if (mode == my_dock::test::FakeHostMode::SlowHello)
    {
        // 模拟冷启动很慢的子进程（真实宿主冷启动要加载 Qt + FFmpeg，实测 2.8 秒）：
        // 连上并握手之前先睡一会儿，用例据此验证握手超时有没有留够余量
        const qint32 delayMs = qEnvironmentVariableIntValue("MYDOCK_FAKE_SLOW_HELLO_MS");
        if (delayMs > 0)
        {
            QThread::msleep(static_cast<unsigned long>(delayMs));
        }
    }

    my_dock::test::FakeWidgetHost::Options options;
    options.mode = mode;
    options.pipeName = qEnvironmentVariable("MYDOCK_FAKE_PIPE");
    options.logPath = logPath;

    my_dock::test::FakeWidgetHost host(options);
    host.setExitHandler(
        [](qint32 exitCode)
        {
            QCoreApplication::exit(exitCode);
        });

    QString error;
    if (!host.start(&error))
    {
        qCWarning(lcFakeHost).noquote() << "cannot start fake host:" << error;
        return 1;
    }
    return QCoreApplication::exec();
}
#endif
