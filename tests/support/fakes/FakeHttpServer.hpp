/**
 * @file   FakeHttpServer.hpp
 * @brief  测试用的本地假 HTTP 服务：监听 127.0.0.1、按请求返回预置 JSON、可故意不响应。
 *
 * @details
 * 天气与 IP 定位模块都通过 `QNetworkAccessManager` 访问 HTTPS 端点。真实 TLS 服务在
 * 单测里没法简单伪造，因此被测模块的端点 URL 全部可注入：用例把端点指向本服务
 * （`http://127.0.0.1:<port>/...`），既覆盖了真实的网络栈，又完全不访问外网。
 *
 * 支持三种行为：
 * - `setFixedResponse()`：所有请求返回同一份响应；
 * - `setResponder()`：按请求 URL 返回不同响应（地理编码 / 预报分开造数据）；
 * - `setSilent(true)`：接受连接但永不应答，用来制造「超时」。
 *
 * @note
 * - 一个连接只处理一个请求：响应头里固定 `Connection: close`，客户端不会复用连接，用例
 *   因此可以靠 `requestCount()` 精确数请求次数。
 * - 故意不派发信号、不写 `Q_OBJECT`：本类用 lambda 连接自己的 `QTcpServer`，不需要 moc。
 * - 只监听回环地址，不做任何形式的端口暴露。
 */

#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QtGlobal>
#include <functional>
#include <memory>

/**
 * @brief 极简本地 HTTP 假服务。
 */
class FakeHttpServer final : public QObject
{
public:
    /**
     * @brief 一份预置响应。
     */
    struct Response
    {
        qint32 statusCode{200};  ///< HTTP 状态码
        QByteArray body;         ///< 响应体（通常是 JSON）
    };

    /**
     * @brief 按请求 URL 生成响应的回调。
     */
    using Responder = std::function<Response(const QUrl& requestUrl)>;

    /**
     * @brief 构造并监听回环地址的随机端口。
     * @param parent 父对象。
     * @note 构造即 `listen(127.0.0.1, 0)`；失败时 `isListening()` 为 false，用例应 `QVERIFY`。
     */
    explicit FakeHttpServer(QObject* parent = nullptr) : QObject(parent)
    {
        const bool listening = m_server.listen(QHostAddress::LocalHost, 0);
        if (!listening)
        {
            return;
        }
        connect(&m_server, &QTcpServer::newConnection, this,
                [this]()
                {
                    onNewConnection();
                });
    }

    /// @brief 是否成功监听。
    bool isListening() const
    {
        return m_server.isListening();
    }

    /// @brief 实际监听端口。
    quint16 port() const
    {
        return m_server.serverPort();
    }

    /**
     * @brief 拼一个指向本服务的 URL。
     * @param path 以 `/` 开头的路径，可带查询串。
     * @return `http://127.0.0.1:<port><path>`。
     */
    QUrl urlFor(const QString& path) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path));
    }

    /**
     * @brief 设置所有请求共用的响应。
     * @param statusCode HTTP 状态码。
     * @param body 响应体。
     */
    void setFixedResponse(qint32 statusCode, QByteArray body)
    {
        m_fixedResponse.statusCode = statusCode;
        m_fixedResponse.body = std::move(body);
        m_responder = nullptr;
    }

    /**
     * @brief 设置按 URL 生成响应的回调。
     * @param responder 回调；为空表示退回固定响应。
     */
    void setResponder(Responder responder)
    {
        m_responder = std::move(responder);
    }

    /**
     * @brief 是否进入「接受连接但不应答」模式。
     * @param silent true 表示不应答，用来触发客户端超时。
     */
    void setSilent(bool silent)
    {
        m_silent = silent;
    }

    /// @brief 已收到的请求数。
    qsizetype requestCount() const
    {
        return m_requests.size();
    }

    /// @brief 已收到的请求 URL 列表（按到达顺序）。
    QList<QUrl> requests() const
    {
        return m_requests;
    }

    /// @brief 清空请求计数与记录（新用例开始时复位）。
    void resetRequests()
    {
        m_requests.clear();
    }

private:
    /**
     * @brief 接受所有待处理连接，并为每个连接挂上「读满请求头就响应」的处理。
     */
    void onNewConnection()
    {
        while (m_server.hasPendingConnections())
        {
            QTcpSocket* socket = m_server.nextPendingConnection();
            if (socket == nullptr)
            {
                continue;
            }
            // 缓冲区按连接隔离：QNetworkAccessManager 每次 GET 都会新建连接。
            auto buffer = std::make_shared<QByteArray>();
            auto answered = std::make_shared<bool>(false);
            connect(socket, &QTcpSocket::readyRead, this,
                    [this, socket, buffer, answered]()
                    {
                        handleReadyRead(socket, buffer, answered);
                    });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    }

    /**
     * @brief 读取请求、记录 URL 并（在非静默模式下）写回响应。
     * @param socket 该请求的连接。
     * @param buffer 该连接的累积缓冲区。
     * @param answered 该连接是否已经应答过（防止同一个连接被重复计数与重复响应）。
     */
    void handleReadyRead(QTcpSocket* socket, const std::shared_ptr<QByteArray>& buffer,
                         const std::shared_ptr<bool>& answered)
    {
        if (socket == nullptr || !buffer || !answered || *answered)
        {
            return;
        }
        buffer->append(socket->readAll());
        const qsizetype headerEnd = buffer->indexOf("\r\n\r\n");
        if (headerEnd < 0)
        {
            return;  // 请求头还没收完
        }
        *answered = true;

        // 请求行形如 `GET /v1/forecast?latitude=1 HTTP/1.1`，只取中间的 target。
        const QByteArray requestLine = buffer->left(headerEnd).split('\n').value(0).trimmed();
        const QList<QByteArray> parts = requestLine.split(' ');
        QString target = QStringLiteral("/");
        if (parts.size() >= 2)
        {
            target = QString::fromUtf8(parts.at(1));
        }
        const QUrl requestUrl = urlFor(target);
        m_requests.append(requestUrl);

        if (m_silent)
        {
            return;  // 故意不应答：客户端会走到超时分支
        }

        const Response response = m_responder ? m_responder(requestUrl) : m_fixedResponse;
        const QByteArray statusText = response.statusCode >= 200 && response.statusCode < 300
                                          ? QByteArrayLiteral("OK")
                                          : QByteArrayLiteral("Error");
        QByteArray header = QByteArrayLiteral("HTTP/1.1 ") +
                            QByteArray::number(response.statusCode) + ' ' + statusText +
                            QByteArrayLiteral(
                                "\r\nContent-Type: application/json; charset=utf-8"
                                "\r\nContent-Length: ") +
                            QByteArray::number(response.body.size()) +
                            QByteArrayLiteral("\r\nConnection: close\r\n\r\n");
        socket->write(header);
        socket->write(response.body);
        socket->flush();
        socket->disconnectFromHost();
    }

    QTcpServer m_server;       ///< 监听器（值成员，随对象析构）
    QList<QUrl> m_requests;    ///< 已收到的请求
    Response m_fixedResponse;  ///< 固定响应
    Responder m_responder;     ///< 按 URL 生成响应；为空表示用固定响应
    bool m_silent{false};      ///< 是否故意不应答
};
