/**
 * @file   IpLocator.cpp
 * @brief  IP 定位实现：一次 GET、超时、分类错误、写 24 小时缓存。
 *
 * @details
 * - 解析器按服务商替换（见 `defaultIpLocatorProvider()`），默认 ipwho.is；
 * - 失败一律转成 `IpLocateError` 经信号返回，不抛异常、不阻塞事件循环；
 * - 命中缓存与「已在请求中」这类同步分支也走排队信号，保证调用方先连接再 `locate()` 也不会
 *   漏掉结果；
 * - 成功后写 `location-cache.json`（`source` 为 `ip`），下次启动 24 小时内不再发请求。
 *
 * @note 日志分类固定 `mydock.widgets.iplocator`。请求 URL 与响应体不进日志（里面是用户公网
 *       IP 的定位结果），只记服务商标识与失败分类。
 *
 * @warning 本文件是整个仓库里除 `WeatherClient.cpp` 之外唯一使用 `QNetworkAccessManager` 的
 *          地方，也是 `scripts/offline-check.ps1` 白名单里的模块。
 */
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStringLiteral>
#include <QTimer>
#include <QVariant>
#include <QtGlobal>
#include <utility>

#include "my_dock/Version.hpp"
#include "widgets/host/IpLocator.hpp"
#include "win/system/LocationCache.hpp"

Q_LOGGING_CATEGORY(lcIpLocator, "mydock.widgets.iplocator")

namespace my_dock::widgets
{
namespace
{
/// 传给 `setTransferTimeout()` 的额外余量（毫秒）：自己的定时器负责报「超时」，
/// Qt 的传输超时只作为兜底，晚 1 秒触发，避免两个超时互相抢结果。
constexpr qint32 kTransferTimeoutGraceMs = 1000;

/// @brief 给服务商看的 User-Agent：带上程序名与版本，便于对方在限流时区分客户端。
/// @return `my_dock/<version> (weather widget)`。
QByteArray userAgent()
{
    return QByteArrayLiteral("my_dock/") + QByteArrayLiteral(MYDOCK_VERSION) +
           QByteArrayLiteral(" (weather widget)");
}

/// @brief 响应里的 `success` 键。
QString keySuccess()
{
    return QStringLiteral("success");
}

/// @brief 响应里的 `message` 键。
QString keyMessage()
{
    return QStringLiteral("message");
}

/// @brief 响应里的 `latitude` 键。
QString keyLatitude()
{
    return QStringLiteral("latitude");
}

/// @brief 响应里的 `longitude` 键。
QString keyLongitude()
{
    return QStringLiteral("longitude");
}

/// @brief 响应里的 `city` 键。
QString keyCity()
{
    return QStringLiteral("city");
}

/// @brief 响应里的 `region` 键。
QString keyRegion()
{
    return QStringLiteral("region");
}

/// @brief 响应里的 `country` 键。
QString keyCountry()
{
    return QStringLiteral("country");
}

/// @brief 翻译上下文：与 `IpLocator` 类名一致，`.ts` 里好找。
const char* translateContext()
{
    return "my_dock::widgets::IpLocator";
}

/**
 * @brief 解析 ipwho.is 的响应。
 * @param root 响应 JSON。
 * @param location 成功时写入结果。
 * @param error 失败时写入细节。
 * @return 失败分类；成功为 `None`。
 * @note 官方文档说明错误既可能表现为 `HTTP 4xx`，也可能表现为 `200 + success:false`
 *       （如保留地址），因此这里两者都要处理。
 */
IpLocateError parseIpWhoIs(const QJsonObject& root, IpLocation* location, QString* error)
{
    if (location == nullptr)
    {
        return IpLocateError::MalformedResponse;
    }
    const QJsonValue success = root.value(keySuccess());
    if (success.isBool() && !success.toBool())
    {
        const QString message = root.value(keyMessage()).toString().trimmed();
        if (error != nullptr)
        {
            *error = message.isEmpty() ? QCoreApplication::translate(translateContext(),
                                                                     "IP 定位服务拒绝了本次请求")
                                       : QCoreApplication::translate(
                                             translateContext(), "IP 定位服务拒绝了本次请求：%1")
                                             .arg(message);
        }
        return IpLocateError::ServiceRejected;
    }

    const QJsonValue latitudeValue = root.value(keyLatitude());
    const QJsonValue longitudeValue = root.value(keyLongitude());
    if (!latitudeValue.isDouble() || !longitudeValue.isDouble())
    {
        if (error != nullptr)
        {
            *error = QCoreApplication::translate(translateContext(), "IP 定位响应缺少经纬度");
        }
        return IpLocateError::MalformedResponse;
    }

    const qreal latitude = latitudeValue.toDouble();
    const qreal longitude = longitudeValue.toDouble();
    if (!win::isValidCoordinate(latitude, longitude))
    {
        if (error != nullptr)
        {
            *error = QCoreApplication::translate(translateContext(), "IP 定位响应的经纬度越界");
        }
        return IpLocateError::MalformedResponse;
    }

    IpLocation parsed;
    parsed.valid = true;
    parsed.latitude = latitude;
    parsed.longitude = longitude;
    parsed.city = root.value(keyCity()).toString().trimmed();
    parsed.region = root.value(keyRegion()).toString().trimmed();
    parsed.country = root.value(keyCountry()).toString().trimmed();
    // 展示名优先用城市：ipwho.is 的 region 是英文行政区名，直接拼给用户看反而更陌生。
    parsed.place = !parsed.city.isEmpty()
                       ? parsed.city
                       : (!parsed.region.isEmpty() ? parsed.region : parsed.country);
    *location = parsed;
    return IpLocateError::None;
}
}  // namespace

QString ipLocateErrorMessage(IpLocateError error)
{
    switch (error)
    {
        case IpLocateError::None:
            return QString();
        case IpLocateError::Network:
            return QCoreApplication::translate(translateContext(),
                                               "网络连接失败，无法查询 IP 位置");
        case IpLocateError::Timeout:
            return QCoreApplication::translate(translateContext(), "查询 IP 位置超时");
        case IpLocateError::HttpStatus:
            return QCoreApplication::translate(translateContext(), "IP 定位服务返回了错误状态码");
        case IpLocateError::MalformedResponse:
            return QCoreApplication::translate(translateContext(), "IP 定位服务返回的数据无法解析");
        case IpLocateError::ServiceRejected:
            return QCoreApplication::translate(translateContext(), "IP 定位服务拒绝了本次请求");
        case IpLocateError::Disabled:
            return QCoreApplication::translate(translateContext(), "IP 定位当前不可用");
    }
    return QString();
}

IpLocatorProvider defaultIpLocatorProvider()
{
    IpLocatorProvider provider;
    provider.id = QStringLiteral("ipwho-is");
    provider.endpoint = QUrl(QStringLiteral("https://ipwho.is/"));
    provider.parser = &parseIpWhoIs;
    provider.attribution =
        QCoreApplication::translate(translateContext(), "IP 定位数据由 ipwho.is 提供");
    return provider;
}

IpLocator::IpLocator(QObject* parent) : QObject(parent)
{
}

IpLocator::~IpLocator() = default;

HttpIpLocator::HttpIpLocator(QObject* parent) : HttpIpLocator(Config{}, nullptr, parent)
{
}

HttpIpLocator::HttpIpLocator(Config config, QObject* parent)
    : HttpIpLocator(std::move(config), nullptr, parent)
{
}

HttpIpLocator::HttpIpLocator(Config config, QNetworkAccessManager* network, QObject* parent)
    : IpLocator(parent), m_config(std::move(config))
{
    if (m_config.cacheFilePath.isEmpty() && m_config.useCache)
    {
        m_config.cacheFilePath = win::LocationCache::defaultFilePath();
    }
    // 契约 §8：跟随系统代理。这是进程级设置，重复调用没有副作用。
    QNetworkProxyFactory::setUseSystemConfiguration(true);

    if (network != nullptr)
    {
        m_network = network;
    }
    else
    {
        m_ownedNetwork = std::make_unique<QNetworkAccessManager>();
        m_network = m_ownedNetwork.get();
    }

    m_timeoutTimer = new QTimer(this);
    m_timeoutTimer->setSingleShot(true);
    connect(m_timeoutTimer, &QTimer::timeout, this, &HttpIpLocator::handleTimeout);
}

HttpIpLocator::~HttpIpLocator()
{
    // 析构时不再发信号：先断开再中止，避免 finished 回调回来访问半析构对象。
    if (m_timeoutTimer != nullptr)
    {
        m_timeoutTimer->stop();
    }
    if (m_reply != nullptr)
    {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

const HttpIpLocator::Config& HttpIpLocator::config() const
{
    return m_config;
}

void HttpIpLocator::setProvider(const IpLocatorProvider& provider)
{
    m_config.provider = provider;
}

void HttpIpLocator::setCacheFilePath(QString filePath)
{
    m_config.cacheFilePath = std::move(filePath);
}

bool HttpIpLocator::isBusy() const
{
    return m_reply != nullptr;
}

void HttpIpLocator::locate()
{
    if (isBusy())
    {
        qCDebug(lcIpLocator) << "已有在途 IP 定位请求，忽略本次调用";
        return;
    }

    IpLocation cached;
    if (tryCached(&cached))
    {
        qCDebug(lcIpLocator) << "命中 24 小时内的 IP 定位缓存，跳过网络请求";
        queueResolved(cached);
        return;
    }

    if (m_network == nullptr || !m_config.provider.endpoint.isValid() ||
        m_config.provider.endpoint.isEmpty() || !m_config.provider.parser)
    {
        qCWarning(lcIpLocator) << "IP 定位配置不完整，无法发起请求";
        queueFailure(IpLocateError::Disabled, ipLocateErrorMessage(IpLocateError::Disabled));
        return;
    }

    QNetworkRequest request(m_config.provider.endpoint);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    // Qt 的传输超时只当兜底，比自己的定时器晚 1 秒，避免两边同时中止导致结果分类摇摆。
    request.setTransferTimeout(qMax(m_config.timeoutMs, 1) + kTransferTimeoutGraceMs);

    m_timedOut = false;
    m_reply = m_network->get(request);
    QNetworkReply* reply = m_reply;
    connect(reply, &QNetworkReply::finished, this,
            [this, reply]()
            {
                handleReply(reply);
            });
    m_timeoutTimer->start(qMax(m_config.timeoutMs, 1));
    qCDebug(lcIpLocator) << "发起 IP 定位请求，服务商" << m_config.provider.id;
}

void HttpIpLocator::cancel()
{
    if (m_reply == nullptr)
    {
        return;
    }
    QNetworkReply* reply = m_reply;
    m_reply = nullptr;
    if (m_timeoutTimer != nullptr)
    {
        m_timeoutTimer->stop();
    }
    m_timedOut = false;
    // 先摘掉指针再中止：abort() 可能同步触发 finished，而那时本轮请求已经作废。
    reply->abort();
    reply->deleteLater();
    qCDebug(lcIpLocator) << "IP 定位请求已取消";
}

void HttpIpLocator::handleTimeout()
{
    if (m_reply == nullptr)
    {
        return;
    }
    m_timedOut = true;
    qCDebug(lcIpLocator) << "IP 定位请求超时，中止在途响应";
    m_reply->abort();
}

void HttpIpLocator::handleReply(QNetworkReply* reply)
{
    if (reply == nullptr)
    {
        return;
    }
    reply->deleteLater();
    if (reply != m_reply)
    {
        // 已被 cancel() 作废，或本轮请求早已收尾：迟到的 finished 直接丢弃。
        return;
    }

    const bool timedOut = m_timedOut;
    m_reply = nullptr;
    if (m_timeoutTimer != nullptr)
    {
        m_timeoutTimer->stop();
    }
    m_timedOut = false;

    if (timedOut)
    {
        queueFailure(IpLocateError::Timeout, ipLocateErrorMessage(IpLocateError::Timeout));
        return;
    }

    const QNetworkReply::NetworkError networkError = reply->error();
    const QVariant statusValue = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const qint32 statusCode = statusValue.isValid() ? statusValue.toInt() : 0;

    // Qt 对 4xx/5xx 也会把 error() 置成 InternalServerError 之类，因此先看状态码：
    // 「服务端明确拒绝」与「连不上」是两个完全不同的失败，调用方要根据它决定是否转去
    // 申请系统定位（服务商拒绝时重试没意义）。
    if (statusCode >= 400)
    {
        queueFailure(IpLocateError::HttpStatus,
                     QCoreApplication::translate(translateContext(), "IP 定位服务返回 HTTP %1")
                         .arg(statusCode));
        return;
    }

    if (networkError != QNetworkReply::NoError)
    {
        const IpLocateError error = networkError == QNetworkReply::TimeoutError
                                        ? IpLocateError::Timeout
                                        : IpLocateError::Network;
        const QString detail =
            error == IpLocateError::Timeout
                ? ipLocateErrorMessage(error)
                : QCoreApplication::translate(translateContext(), "查询 IP 位置失败：%1")
                      .arg(reply->errorString());
        queueFailure(error, detail);
        return;
    }

    if (statusCode < 200 || statusCode >= 300)
    {
        queueFailure(IpLocateError::HttpStatus,
                     QCoreApplication::translate(translateContext(), "IP 定位服务返回 HTTP %1")
                         .arg(statusCode));
        return;
    }

    const QByteArray payload = reply->readAll();
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
    {
        queueFailure(IpLocateError::MalformedResponse,
                     ipLocateErrorMessage(IpLocateError::MalformedResponse));
        return;
    }

    IpLocation location;
    QString detail;
    const IpLocateError parseResult =
        m_config.provider.parser(document.object(), &location, &detail);
    if (parseResult != IpLocateError::None)
    {
        queueFailure(parseResult, detail.isEmpty() ? ipLocateErrorMessage(parseResult) : detail);
        return;
    }
    if (!location.valid)
    {
        queueFailure(IpLocateError::MalformedResponse,
                     ipLocateErrorMessage(IpLocateError::MalformedResponse));
        return;
    }

    // 只有拿到有效结果才写缓存；失败不写，避免把「上次成功」伪装成「刚刚成功」。
    if (m_config.useCache && !m_config.cacheFilePath.isEmpty())
    {
        win::LocationCache cache(m_config.cacheFilePath);
        win::CachedLocation entry;
        entry.valid = true;
        entry.latitude = location.latitude;
        entry.longitude = location.longitude;
        entry.place = location.place;
        entry.source = win::LocationSource::Ip;
        entry.fetchedAtSecs = QDateTime::currentSecsSinceEpoch();
        if (!cache.saveLocation(entry))
        {
            qCWarning(lcIpLocator) << "写入 IP 定位缓存失败，继续使用本次结果";
        }
    }

    qCDebug(lcIpLocator) << "IP 定位成功";
    queueResolved(location);
}

bool HttpIpLocator::tryCached(IpLocation* location) const
{
    if (location == nullptr || !m_config.useCache || m_config.cacheFilePath.isEmpty())
    {
        return false;
    }
    const win::LocationCache cache(m_config.cacheFilePath);
    win::CachedLocation cached;
    if (!cache.loadLocation(&cached) || !cached.valid)
    {
        return false;
    }
    // 只复用自己写进去的 IP 结果：手动地点与系统定位由别处负责，不能拿来冒充 IP 定位。
    if (cached.source != win::LocationSource::Ip)
    {
        return false;
    }
    const qint64 maxAgeSecs = static_cast<qint64>(qMax(m_config.cacheHours, 0)) * 3600;
    if (!cached.isFresh(QDateTime::currentSecsSinceEpoch(), maxAgeSecs))
    {
        return false;
    }

    IpLocation parsed;
    parsed.valid = true;
    parsed.latitude = cached.latitude;
    parsed.longitude = cached.longitude;
    parsed.place = cached.place;
    *location = parsed;
    return true;
}

void HttpIpLocator::queueResolved(const IpLocation& location)
{
    QMetaObject::invokeMethod(
        this,
        [this, location]()
        {
            emit locationResolved(location);
        },
        Qt::QueuedConnection);
}

void HttpIpLocator::queueFailure(IpLocateError error, const QString& detail)
{
    QMetaObject::invokeMethod(
        this,
        [this, error, detail]()
        {
            emit locateFailed(error, detail);
        },
        Qt::QueuedConnection);
}
}  // namespace my_dock::widgets
