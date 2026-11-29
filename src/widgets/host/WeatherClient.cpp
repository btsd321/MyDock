/**
 * @file   WeatherClient.cpp
 * @brief  天气客户端实现：取坐标 → 请求 Open-Meteo → 发快照与退避。
 *
 * @details
 * 本文件只管流程（状态机、定时器、退避、缓存作废），不解析字段、不查映射表：
 * WMO 映射、文案与坐标解析在 `WeatherConditions.cpp`，响应 JSON 解析在
 * `WeatherPayload.cpp`。
 *
 * @note 日志分类固定 `mydock.widgets.weather`。不打印完整请求 URL（里面有用户的经纬度），
 *       只在失败时记分类与细节。
 */
#include <QDateTime>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QTimer>
#include <QUrlQuery>
#include <QtGlobal>
#include <utility>

#include "widgets/host/WeatherClient.hpp"

Q_LOGGING_CATEGORY(lcWeather, "mydock.widgets.weather")

namespace my_dock::widgets
{
WeatherClient::WeatherClient(QObject* parent) : WeatherClient(WeatherEndpoints{}, nullptr, parent)
{
}

WeatherClient::WeatherClient(WeatherEndpoints endpoints, QObject* parent)
    : WeatherClient(std::move(endpoints), nullptr, parent)
{
}

WeatherClient::WeatherClient(WeatherEndpoints endpoints, QNetworkAccessManager* network,
                             QObject* parent)
    : QObject(parent), m_endpoints(std::move(endpoints))
{
    if (m_endpoints.locationCacheFilePath.isEmpty())
    {
        m_endpoints.locationCacheFilePath = win::LocationCache::defaultFilePath();
    }
    // 契约 §8：跟随系统代理。进程级设置，重复调用无副作用。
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

    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setSingleShot(true);
    connect(m_refreshTimer, &QTimer::timeout, this, &WeatherClient::refresh);

    m_timeoutTimer = new QTimer(this);
    m_timeoutTimer->setSingleShot(true);
    connect(m_timeoutTimer, &QTimer::timeout, this, &WeatherClient::handleTimeout);

    m_snapshot = unknownWeatherSnapshot();
    m_settings.refreshMinutes =
        qBound(kMinWeatherRefreshMinutes, m_settings.refreshMinutes, kMaxWeatherRefreshMinutes);
}

WeatherClient::~WeatherClient()
{
    // 析构时不再发信号：先摘指针再中止，避免 finished 回调访问半析构对象。
    m_enabled = false;
    if (m_refreshTimer != nullptr)
    {
        m_refreshTimer->stop();
    }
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

void WeatherClient::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
    {
        return;
    }
    m_enabled = enabled;
    if (!enabled)
    {
        m_refreshTimer->stop();
        abortCurrentRequest();
        m_consecutiveFailures = 0;
        qCInfo(lcWeather) << "天气模块停用：停止全部请求与定时器";
        return;
    }
    m_consecutiveFailures = 0;
    qCInfo(lcWeather) << "天气模块启用";
    refresh();
}

bool WeatherClient::isEnabled() const
{
    return m_enabled;
}

void WeatherClient::setSettings(const WeatherSettings& settings)
{
    WeatherSettings normalized = settings;
    normalized.location = normalized.location.trimmed();
    normalized.refreshMinutes =
        qBound(kMinWeatherRefreshMinutes, normalized.refreshMinutes, kMaxWeatherRefreshMinutes);

    const bool locationChanged = normalized.location != m_settings.location;
    const bool intervalChanged = normalized.refreshMinutes != m_settings.refreshMinutes;
    m_settings = normalized;

    if (locationChanged)
    {
        // 手动地点变了：旧坐标、旧快照与旧退避都不再对应这个地方，全部作废——
        // 新地点的首次失败不该继承旧地点已经攒到第几档的退避。
        m_consecutiveFailures = 0;
        invalidate();
        if (m_enabled)
        {
            abortCurrentRequest();
            refresh();
        }
        return;
    }
    if (intervalChanged && m_enabled && m_reply == nullptr)
    {
        scheduleNext(refreshIntervalMs());
    }
}

WeatherSettings WeatherClient::settings() const
{
    return m_settings;
}

void WeatherClient::setCoordinates(qreal latitude, qreal longitude, QString place,
                                   win::LocationSource source)
{
    if (!isValidWeatherCoordinate(latitude, longitude))
    {
        qCWarning(lcWeather) << "注入的坐标不合法，已忽略";
        return;
    }
    const qint64 nowSecs = QDateTime::currentSecsSinceEpoch();
    m_hasCoordinates = true;
    m_latitude = latitude;
    m_longitude = longitude;
    m_place = std::move(place);
    // 换地点等于换目标：旧地点的退避档位不该传给新地点。
    m_consecutiveFailures = 0;
    // 有效期与定位缓存一致；关闭缓存（0）时记 0，表示「本次会话内一直有效、不落盘」。
    const qint64 validitySecs = locationCacheSeconds();
    m_coordinatesExpireAtSecs = validitySecs > 0 ? nowSecs + validitySecs : 0;

    // 写缓存只为下次启动少定位一次（契约 §8）；关闭缓存时不写盘，也不动已有条目。
    if (validitySecs > 0 && !m_endpoints.locationCacheFilePath.isEmpty())
    {
        win::LocationCache cache(m_endpoints.locationCacheFilePath);
        win::CachedLocation entry;
        entry.valid = true;
        entry.latitude = latitude;
        entry.longitude = longitude;
        entry.place = m_place;
        entry.source = source;
        entry.fetchedAtSecs = nowSecs;
        if (!cache.saveLocation(entry))
        {
            qCWarning(lcWeather) << "写入定位缓存失败，继续使用注入的坐标";
        }
    }

    invalidate();
    if (m_enabled)
    {
        abortCurrentRequest();
        refresh();
    }
}

void WeatherClient::clearCoordinates()
{
    // 先中止在途请求：否则旧地点的应答仍会 emit 快照，而紧接着的 refresh() 又因
    // m_reply != nullptr 直接返回，界面会一直停在旧地点。
    abortCurrentRequest();
    m_hasCoordinates = false;
    m_latitude = 0.0;
    m_longitude = 0.0;
    m_place.clear();
    m_coordinatesExpireAtSecs = 0;

    // 只清内存不够：下一次 refresh() 会把刚清掉的坐标从 location-cache.json 读回来。
    // 用「无效条目」覆盖，LocationCache 会把 location 键整个删掉，行为与「从未定位过」一致。
    if (!m_endpoints.locationCacheFilePath.isEmpty())
    {
        win::LocationCache cache(m_endpoints.locationCacheFilePath);
        if (!cache.saveLocation(win::CachedLocation{}))
        {
            qCWarning(lcWeather) << "清除定位缓存失败，下次启动可能复用旧坐标";
        }
    }

    invalidate();
}

bool WeatherClient::hasCoordinates() const
{
    if (!m_hasCoordinates)
    {
        return false;
    }
    // 0 表示「没启用定位缓存」：坐标只在本次会话内有效，不参与过期判断。
    if (m_coordinatesExpireAtSecs <= 0)
    {
        return true;
    }
    return QDateTime::currentSecsSinceEpoch() < m_coordinatesExpireAtSecs;
}

#ifdef MYDOCK_TESTING
void WeatherClient::setLocationValiditySecondsForTesting(qint32 seconds)
{
    m_locationValidityOverrideSecs = seconds;
}
#endif

void WeatherClient::refresh()
{
    if (!m_enabled)
    {
        return;
    }
    if (m_reply != nullptr || m_stage != Stage::Idle)
    {
        qCDebug(lcWeather) << "已有在途天气请求，忽略本次刷新";
        return;
    }
    startRefresh();
}

void WeatherClient::invalidate()
{
    m_snapshot = unknownWeatherSnapshot();
    m_snapshotFetchedAtSecs = 0;
}

WeatherSnapshot WeatherClient::currentSnapshot() const
{
    return m_snapshot;
}

WeatherError WeatherClient::lastError() const
{
    return m_lastError;
}

qint32 WeatherClient::consecutiveFailures() const
{
    return m_consecutiveFailures;
}

void WeatherClient::startRefresh()
{
    const qint64 nowSecs = QDateTime::currentSecsSinceEpoch();

    // 1) 内存缓存仍新鲜：直接重放，省一次请求（缓存只用于省请求，不作为失败兜底）。
    if (m_snapshot.valid && m_snapshotFetchedAtSecs > 0 &&
        nowSecs - m_snapshotFetchedAtSecs < refreshIntervalMs() / 1000)
    {
        qCDebug(lcWeather) << "重放内存中的天气快照，不发起请求";
        m_lastError = WeatherError::None;
        emit snapshotChanged(m_snapshot);
        scheduleNext(refreshIntervalMs());
        return;
    }

    // 2) 手动地点优先级最高（契约 §8 第 1 级）。
    if (!m_settings.location.isEmpty())
    {
        qreal latitude = 0.0;
        qreal longitude = 0.0;
        if (parseCoordinatePair(m_settings.location, &latitude, &longitude))
        {
            requestForecast(latitude, longitude, m_settings.location);
            return;
        }
        requestGeocode(m_settings.location);
        return;
    }

    // 3) 注入的坐标；每次刷新都复查有效期，长驻进程不能一直用启动时那份坐标。
    //    与 hasCoordinates() 同一口径：0 表示没启用缓存、本次会话内一直有效。
    if (m_hasCoordinates)
    {
        if (hasCoordinates())
        {
            requestForecast(m_latitude, m_longitude, m_place);
            return;
        }
        qCInfo(lcWeather) << "注入的坐标已过期，重新定位";
        m_hasCoordinates = false;
        m_coordinatesExpireAtSecs = 0;
    }

    // 4) 24 小时内的定位缓存：省一次 IP 定位。
    if (!m_endpoints.locationCacheFilePath.isEmpty())
    {
        const win::LocationCache cache(m_endpoints.locationCacheFilePath);
        win::CachedLocation cached;
        const qint64 maxAgeSecs = locationCacheSeconds();
        if (cache.loadLocation(&cached) && cached.valid && cached.isFresh(nowSecs, maxAgeSecs))
        {
            m_hasCoordinates = true;
            m_latitude = cached.latitude;
            m_longitude = cached.longitude;
            m_place = cached.place;
            m_coordinatesExpireAtSecs = cached.fetchedAtSecs + maxAgeSecs;
            requestForecast(m_latitude, m_longitude, m_place);
            return;
        }
    }

    // 5) 没有任何地点：请宿主去定位。这不是网络失败，按正常周期重试即可。
    qCInfo(lcWeather) << "没有地点信息，请求宿主先做 IP 或系统定位";
    m_lastError = WeatherError::NoLocation;
    publishUnknown();
    emit errorOccurred(weatherErrorMessage(WeatherError::NoLocation));
    emit locationRequired();
    scheduleNext(refreshIntervalMs());
}

void WeatherClient::requestGeocode(const QString& city)
{
    if (m_endpoints.geocoding.isEmpty() || !m_endpoints.geocoding.isValid())
    {
        handleFailure(WeatherError::Disabled, weatherErrorMessage(WeatherError::Disabled));
        return;
    }
    QUrl url(m_endpoints.geocoding);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("name"), city);
    query.addQueryItem(QStringLiteral("count"), QStringLiteral("1"));
    query.addQueryItem(QStringLiteral("language"), QStringLiteral("zh"));
    query.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
    url.setQuery(query);
    m_pendingPlace = city;
    sendRequest(url, Stage::Geocoding);
}

void WeatherClient::requestForecast(qreal latitude, qreal longitude, const QString& place)
{
    if (m_endpoints.forecast.isEmpty() || !m_endpoints.forecast.isValid())
    {
        handleFailure(WeatherError::Disabled, weatherErrorMessage(WeatherError::Disabled));
        return;
    }
    QUrl url(m_endpoints.forecast);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("latitude"), QString::number(latitude, 'f', 4));
    query.addQueryItem(QStringLiteral("longitude"), QString::number(longitude, 'f', 4));
    // 只返回请求里列出的变量：is_day 必须在列表里，否则夜间晴会被判成白天（sun）。
    query.addQueryItem(QStringLiteral("current"),
                       QStringLiteral("temperature_2m,weather_code,relative_humidity_2m,"
                                      "wind_speed_10m,is_day"));
    query.addQueryItem(QStringLiteral("daily"),
                       QStringLiteral("weather_code,temperature_2m_max,temperature_2m_min"));
    query.addQueryItem(QStringLiteral("timezone"), QStringLiteral("auto"));
    url.setQuery(query);
    m_pendingPlace = place;
    sendRequest(url, Stage::Forecast);
}

void WeatherClient::publishUnknown()
{
    m_snapshot = unknownWeatherSnapshot();
    m_snapshotFetchedAtSecs = 0;
    // 连续失败时不要每次都发同一个快照：只在「刚由有效变未知」或「第一次未知」时通知界面。
    if (m_publishedValidSnapshot || !m_unknownPublished)
    {
        m_publishedValidSnapshot = false;
        m_unknownPublished = true;
        emit snapshotChanged(m_snapshot);
    }
}

void WeatherClient::handleSuccess(const WeatherSnapshot& snapshot)
{
    m_consecutiveFailures = 0;
    m_lastError = WeatherError::None;
    m_snapshot = snapshot;
    m_snapshotFetchedAtSecs = QDateTime::currentSecsSinceEpoch();
    m_publishedValidSnapshot = true;
    m_unknownPublished = false;
    qCDebug(lcWeather) << "天气快照已更新";
    emit snapshotChanged(m_snapshot);
    scheduleNext(refreshIntervalMs());
}

void WeatherClient::handleFailure(WeatherError error, const QString& detail)
{
    ++m_consecutiveFailures;
    m_lastError = error;
    // 契约 §8：失败不显示上次缓存，内存里的旧快照在这里一起作废。
    publishUnknown();
    const QString message = detail.isEmpty() ? weatherErrorMessage(error) : detail;
    qCWarning(lcWeather) << "天气请求失败，分类" << static_cast<qint32>(error) << message;
    emit errorOccurred(message);
    const qint32 delayMs = nextRetryDelayMs();
    emit retryScheduled(delayMs);
    scheduleNext(delayMs);
}

void WeatherClient::scheduleNext(qint32 delayMs)
{
    if (!m_enabled || m_refreshTimer == nullptr)
    {
        return;
    }
    m_refreshTimer->start(qMax(delayMs, 1));
}

qint32 WeatherClient::refreshIntervalMs() const
{
    const qint32 minutes =
        qBound(kMinWeatherRefreshMinutes, m_settings.refreshMinutes, kMaxWeatherRefreshMinutes);
    return minutes * 60 * 1000;
}

qint64 WeatherClient::locationCacheSeconds() const
{
#ifdef MYDOCK_TESTING
    if (m_locationValidityOverrideSecs >= 0)
    {
        return m_locationValidityOverrideSecs;
    }
#endif
    // 契约 §8：定位结果缓存 24 小时。0（或负值）= 关闭磁盘缓存：每次启动都重新定位，
    // 与 HttpIpLocator 的 `isFresh(now, 0) == false` 口径一致。
    return static_cast<qint64>(qMax(m_endpoints.locationCacheHours, 0)) * 3600;
}

qint32 WeatherClient::nextRetryDelayMs() const
{
    const qsizetype index = static_cast<qsizetype>(m_consecutiveFailures) - 1;
    if (index >= 0 && index < m_endpoints.backoffMs.size())
    {
        return qMax(m_endpoints.backoffMs.at(index), 1);
    }
    // 退避序列用完：回到正常刷新周期（契约 §8「之后回到正常刷新周期」）。
    return refreshIntervalMs();
}
}  // namespace my_dock::widgets
