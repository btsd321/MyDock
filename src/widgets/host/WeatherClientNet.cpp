/**
 * @file   WeatherClientNet.cpp
 * @brief  天气客户端的网络层：发请求、单次超时、应答分派与中止。
 *
 * @details
 * `WeatherClient` 按职责拆成两个实现文件，本文件只放「一次 HTTP 往返」相关的部分：
 * - `sendRequest()` / `handleTimeout()` / `handleReply()`：发 GET、自己的超时定时器、
 *   按 `Stage` 把应答交给地理编码或预报解析；
 * - `abortCurrentRequest()`：停用、改设置、换坐标时中止在途请求。
 * 取数流程（状态机、退避、缓存）在 `WeatherClient.cpp`，响应字段解析在
 * `WeatherPayload.cpp`。
 *
 * @note 日志分类与 `WeatherClient.cpp` 相同（`mydock.widgets.weather`），但这里用不同的
 *       变量名：`Q_LOGGING_CATEGORY` 每个 TU 各定义一个对象，同名变量会重复定义。
 *
 * @warning 请求 URL 与响应体不进日志：里面有用户的经纬度。
 */
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QVariant>
#include <QtGlobal>

#include "my_dock/Version.hpp"
#include "widgets/host/WeatherClient.hpp"
#include "widgets/host/WeatherPayload.hpp"

Q_LOGGING_CATEGORY(lcWeatherNet, "mydock.widgets.weather")

namespace my_dock::widgets
{
namespace
{
/// 翻译上下文：与 `WeatherClient` 类名一致。
const char* translateContext()
{
    return "my_dock::widgets::WeatherClient";
}

/// @brief 给服务商看的 User-Agent：`my_dock/<version> (weather widget)`。
QByteArray userAgent()
{
    return QByteArrayLiteral("my_dock/") + QByteArrayLiteral(MYDOCK_VERSION) +
           QByteArrayLiteral(" (weather widget)");
}
}  // namespace
void WeatherClient::sendRequest(const QUrl& url, Stage stage)
{
    if (m_network == nullptr)
    {
        handleFailure(WeatherError::Disabled, weatherErrorMessage(WeatherError::Disabled));
        return;
    }
    m_stage = stage;
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    // 自己的定时器负责报「超时」；Qt 的传输超时晚 1 秒触发，只作兜底。
    request.setTransferTimeout(qMax(m_endpoints.timeoutMs, 1) + kWeatherTransferTimeoutGraceMs);

    m_timedOut = false;
    m_reply = m_network->get(request);
    QNetworkReply* reply = m_reply;
    connect(reply, &QNetworkReply::finished, this,
            [this, reply]()
            {
                handleReply(reply);
            });
    m_timeoutTimer->start(qMax(m_endpoints.timeoutMs, 1));
    qCDebug(lcWeatherNet) << "发起天气请求，阶段" << static_cast<qint32>(stage);
}

void WeatherClient::handleTimeout()
{
    if (m_reply == nullptr)
    {
        return;
    }
    m_timedOut = true;
    qCDebug(lcWeatherNet) << "天气请求超时，中止在途响应";
    m_reply->abort();
}

void WeatherClient::handleReply(QNetworkReply* reply)
{
    if (reply == nullptr)
    {
        return;
    }
    reply->deleteLater();
    if (reply != m_reply)
    {
        return;  // 已被中止或作废的迟到响应
    }

    const Stage stage = m_stage;
    const bool timedOut = m_timedOut;
    m_reply = nullptr;
    m_stage = Stage::Idle;
    if (m_timeoutTimer != nullptr)
    {
        m_timeoutTimer->stop();
    }
    m_timedOut = false;

    if (timedOut)
    {
        handleFailure(WeatherError::Timeout, weatherErrorMessage(WeatherError::Timeout));
        return;
    }

    const QNetworkReply::NetworkError networkError = reply->error();
    const QVariant statusValue = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const qint32 statusCode = statusValue.isValid() ? statusValue.toInt() : 0;

    // Qt 对 4xx/5xx 也会把 error() 置成 InternalServerError 之类，因此**先看状态码**：
    // 只有这样才能把「服务端明确拒绝」与「根本连不上」分开报给用户。
    if (statusCode >= 400)
    {
        handleFailure(WeatherError::HttpStatus,
                      QCoreApplication::translate(translateContext(), "天气服务返回 HTTP %1")
                          .arg(statusCode));
        return;
    }

    if (networkError != QNetworkReply::NoError)
    {
        if (networkError == QNetworkReply::TimeoutError)
        {
            handleFailure(WeatherError::Timeout, weatherErrorMessage(WeatherError::Timeout));
            return;
        }
        handleFailure(WeatherError::Network,
                      QCoreApplication::translate(translateContext(), "获取天气失败：%1")
                          .arg(reply->errorString()));
        return;
    }

    if (statusCode < 200 || statusCode >= 300)
    {
        handleFailure(WeatherError::HttpStatus,
                      QCoreApplication::translate(translateContext(), "天气服务返回 HTTP %1")
                          .arg(statusCode));
        return;
    }

    const QByteArray payload = reply->readAll();
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
    {
        handleFailure(WeatherError::MalformedResponse,
                      weatherErrorMessage(WeatherError::MalformedResponse));
        return;
    }

    if (stage == Stage::Geocoding)
    {
        qreal latitude = 0.0;
        qreal longitude = 0.0;
        QString place;
        if (!parseGeocodePayload(document.object(), &latitude, &longitude, &place))
        {
            handleFailure(WeatherError::GeocodeMiss,
                          QCoreApplication::translate(translateContext(), "找不到地点「%1」")
                              .arg(m_settings.location));
            return;
        }
        // 地理编码只负责把名字换成坐标，拿到坐标后再走预报阶段。
        requestForecast(latitude, longitude, place);
        return;
    }

    WeatherSnapshot snapshot;
    if (!parseForecastPayload(document.object(), m_pendingPlace, &snapshot))
    {
        handleFailure(WeatherError::MalformedResponse,
                      weatherErrorMessage(WeatherError::MalformedResponse));
        return;
    }
    handleSuccess(snapshot);
}

void WeatherClient::abortCurrentRequest()
{
    m_stage = Stage::Idle;
    m_timedOut = false;
    if (m_timeoutTimer != nullptr)
    {
        m_timeoutTimer->stop();
    }
    if (m_reply == nullptr)
    {
        return;
    }
    QNetworkReply* reply = m_reply;
    m_reply = nullptr;
    reply->abort();
    reply->deleteLater();
}
}  // namespace my_dock::widgets
