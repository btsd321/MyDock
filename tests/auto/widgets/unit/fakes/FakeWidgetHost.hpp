/**
 * @file   FakeWidgetHost.hpp
 * @brief  测试用假宿主：按模式复现正常、崩溃、不响应心跳与协议违规的宿主行为。
 *
 * @details
 * `WidgetHostSupervisor` 的用例需要一个**真实进程**当宿主（崩溃与心跳都依赖进程边界），
 * 因此假宿主是一个独立可执行文件，用 `ipc::FrameCodec` 组帧，与真实宿主的协议完全一致：
 * - `normal`：正确握手、回心跳、响应 `widget.*` 与 `host.setSkin`；
 * - `crash-on-start`：进程启动即退出（退出码 1）；
 * - `crash-after-hello`：握手成功后立即退出；
 * - `no-heartbeat`：握手正常但不回 `host.ping`，进程保持存活；
 * - `bad-token`：握手令牌错误；
 * - `bad-protocol`：握手协议版本错误；
 * - `reverse-request`：握手成功后把 `widget.list`（dock→宿主方法）当请求发给 dock。
 * - `slow-hello`：连上之前先等 `MYDOCK_FAKE_SLOW_HELLO_MS` 毫秒，模拟冷启动很慢的子进程。
 *
 * @note
 * - 模式与参数都从**环境变量**读（`MYDOCK_FAKE_MODE` / `MYDOCK_FAKE_PIPE` /
 *   `MYDOCK_FAKE_LOG`），因为 `QProcess` 会继承父进程环境，用例不需要给生产代码
 *   `WidgetHostSupervisor` 加"传参"这条只给测试用的通道；命令行参数同名覆盖环境变量。
 * - 收到的每条方法都追加到日志文件：用例靠它断言「关闭时先 `host.shutdown` 再退出」。
 * - 本文件编译进两个目标：`my_dock_FakeWidgetHost`（定义 `MYDOCK_FAKE_HOST_MAIN`，
 *   带 `main`）与 `tst_hostsupervisor`（不带 `main`，只为主代码可见）。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <functional>
#include <memory>

#include "ipc/FrameCodec.hpp"
#include "ipc/IpcMessage.hpp"
#include "widgets/host/WidgetProtocol.hpp"

class QLocalSocket;

namespace my_dock::test
{
/**
 * @brief 假宿主的行为模式。
 */
enum class FakeHostMode : qint32
{
    Normal = 0,           ///< 正常：握手、心跳、响应命令
    CrashOnStart = 1,     ///< 启动即退出
    CrashAfterHello = 2,  ///< 握手成功后退出
    NoHeartbeat = 3,      ///< 不回心跳但仍存活
    BadToken = 4,         ///< 握手令牌错误
    BadProtocol = 5,      ///< 握手协议版本错误
    ReverseRequest = 6,   ///< 握手后发反方向请求
    SlowHello = 7         ///< 连上之前先睡一会儿（冷启动慢）
};

/**
 * @brief 解析模式名称。
 * @param text 形如 `crash-on-start` 的文本。
 * @return 认识的模式；不认识时返回 `Normal`（并记一条 warning）。
 */
FakeHostMode fakeHostModeFromText(QStringView text);

/**
 * @brief 取模式的线上名称。
 * @param mode 模式。
 * @return 形如 `no-heartbeat` 的文本。
 */
QString fakeHostModeName(FakeHostMode mode);

/**
 * @brief 假宿主进程。
 *
 * @details 用一个 `QLocalSocket` 扮演客户端：连上后发 `host.hello`，收到 `ok:true` 就算
 * 握手完成，之后按模式回心跳与命令。
 *
 * @warning 只用于测试：不做任何输入校验，也不落盘实例数据。
 */
class FakeWidgetHost final
{
public:
    /**
     * @brief 运行参数。
     */
    struct Options
    {
        FakeHostMode mode{FakeHostMode::Normal};  ///< 行为模式
        QString pipeName;                         ///< 管道名；空表示按契约计算
        QString logPath;                          ///< 日志文件；空表示不写
    };

    /**
     * @brief 构造假宿主。
     * @param options 运行参数。
     */
    explicit FakeWidgetHost(Options options);

    ~FakeWidgetHost();

    Q_DISABLE_COPY(FakeWidgetHost)

    /**
     * @brief 开始连接 dock 并发起握手。
     * @param error 可选错误输出（只在同步失败时写）。
     * @return 已发起返回 true。
     * @note 进程需要在事件循环里跑，退出码由 `exitRequested` 回调决定。
     */
    bool start(QString* error = nullptr);

    /**
     * @brief 设置进程退出回调。
     * @param handler 收到参数时表示应结束事件循环，参数为建议退出码。
     */
    void setExitHandler(std::function<void(qint32)> handler);

private:
    /// @brief 连接建立：发 `host.hello`。
    void sendHello();

    /// @brief 读管道并逐帧分发。
    void onReadyRead();

    /**
     * @brief 分发一帧。
     * @param message 消息。
     */
    void dispatch(const my_dock::ipc::Message& message);

    /**
     * @brief 按模式响应一条 dock 请求（normal 模式下全部成功）。
     * @param message 请求。
     */
    void answerRequest(const my_dock::ipc::Message& message);

    /**
     * @brief 写一帧。
     * @param message 消息。
     * @return 已写出返回 true。
     */
    bool writeMessage(const my_dock::ipc::Message& message);

    /**
     * @brief 追加一行日志。
     * @param line 内容（不带换行）。
     */
    void log(const QString& line);

    /**
     * @brief 请求结束进程。
     * @param exitCode 建议退出码。
     */
    void exitWith(qint32 exitCode);

    Options m_options;                          ///< 运行参数
    my_dock::ipc::FrameCodec m_codec;           ///< 小部件协议参数下的编解码器
    std::unique_ptr<QLocalSocket> m_socket;     ///< 与 dock 的连接
    QByteArray m_receiveBuffer;                 ///< 接收缓冲
    QString m_token;                            ///< 从环境变量读到的令牌
    qint32 m_helloId{1};                        ///< `host.hello` 的请求 id
    bool m_handshaked{false};                   ///< 是否已握手
    bool m_exited{false};                       ///< 是否已请求退出
    std::function<void(qint32)> m_exitHandler;  ///< 退出回调
};
}  // namespace my_dock::test
