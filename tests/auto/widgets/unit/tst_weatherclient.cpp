/**
 * @file   tst_weatherclient.cpp
 * @brief  WeatherClient 的单元测试：预报解析、WMO 映射、地理编码、失败与退避、启用开关。
 *
 * @details
 * 全部用例都指向 `tests/support/fakes/FakeHttpServer.hpp` 起的本地假服务，**不访问外网**：
 * 端点 URL 由 `WeatherEndpoints` 注入，退避间隔压到几十毫秒，因此不需要等真实的一分钟。
 *
 * 覆盖范围：
 * - 正常预报解析（当前天气 + 3 天预报 + 请求参数）；
 * - WMO 代码映射（含未覆盖代码 → `cloud-question`、夜间晴 → `moon-stars`）；
 * - 地理编码命中（先请求 search 再请求 forecast）与未命中；
 * - 超时、HTTP 500、坏 JSON；
 * - 退避序列 30/60/120 毫秒后回到正常刷新周期；
 * - `setEnabled(false)` 之后不再发请求；
 * - 失败时不重放上次缓存（契约 §8 的硬要求）；
 * - 内存缓存只用于省请求。
 *
 * @note `QTEST_GUILESS_MAIN`：本类不创建窗口，普通 ctest 即可跑。
 */

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>
#include <QUrlQuery>
#include <QtGlobal>
#include <memory>

#include <QtTest/QtTest>

#include "fakes/FakeHttpServer.hpp"
#include "widgets/host/WeatherClient.hpp"
#include "widgets/host/WeatherClientTestApi.hpp"

using my_dock::widgets::WeatherClientTestApi;
#include "win/system/LocationCache.hpp"

using my_dock::widgets::WeatherClient;
using my_dock::widgets::WeatherEndpoints;
using my_dock::widgets::WeatherError;
using my_dock::widgets::WeatherSettings;
using my_dock::widgets::WeatherSnapshot;

namespace
{
/// @brief 一份结构完整的预报响应：当前天气晴（代码 1、白天），预报 4 天里只取前 3 天。
QByteArray forecastBody()
{
    return QByteArrayLiteral(R"({
        "latitude": 31.86,
        "longitude": 117.28,
        "timezone": "Asia/Shanghai",
        "current": {
            "time": "2026-11-20T10:00",
            "temperature_2m": 21.5,
            "weather_code": 1,
            "relative_humidity_2m": 62,
            "wind_speed_10m": 11.3,
            "is_day": 1
        },
        "daily": {
            "time": ["2026-11-20", "2026-11-21", "2026-11-22", "2026-11-23"],
            "weather_code": [61, 71, 95, 2],
            "temperature_2m_max": [23.4, 21.0, 19.5, 20.1],
            "temperature_2m_min": [13.2, 12.0, 11.5, 12.4]
        }
    })");
}

/// @brief 白天晴的预报响应：`is_day` 为 1，图标必须是 sun。
QByteArray dayForecastBody()
{
    return QByteArrayLiteral(R"({
        "current": {"temperature_2m": 22.0, "weather_code": 0, "is_day": 1},
        "daily": {
            "time": ["2026-11-20"],
            "weather_code": [0],
            "temperature_2m_max": [25.0],
            "temperature_2m_min": [14.0]
        }
    })");
}

/// @brief 夜间晴的预报响应：`is_day` 为 0，图标必须是 moon-stars。
QByteArray nightForecastBody()
{
    return QByteArrayLiteral(R"({
        "current": {"temperature_2m": 8.0, "weather_code": 0, "is_day": 0},
        "daily": {
            "time": ["2026-11-20"],
            "weather_code": [0],
            "temperature_2m_max": [12.0],
            "temperature_2m_min": [4.0]
        }
    })");
}

/// @brief 未覆盖的 WMO 代码（42 不在 Open-Meteo 的取值表里）。
QByteArray unknownCodeBody()
{
    return QByteArrayLiteral(R"({
        "current": {"temperature_2m": 5.0, "weather_code": 42, "is_day": 1},
        "daily": {
            "time": ["2026-11-20"],
            "weather_code": [42],
            "temperature_2m_max": [9.0],
            "temperature_2m_min": [1.0]
        }
    })");
}

/// @brief 地理编码命中：南京。
QByteArray geocodeHitBody()
{
    return QByteArrayLiteral(R"({
        "generationtime_ms": 0.5,
        "results": [
            {"id": 1799962, "name": "南京", "latitude": 32.06, "longitude": 118.79,
             "country": "中国", "admin1": "江苏"}
        ]
    })");
}

/// @brief 地理编码未命中：`results` 为空数组。
QByteArray geocodeMissBody()
{
    return QByteArrayLiteral(R"({"generationtime_ms": 0.2, "results": []})");
}
}  // namespace

/**
 * @brief WeatherClient 测试夹具。
 */
class WeatherClientTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 注册自定义类型，供 QSignalSpy 取值。
     */
    void initTestCase();

    /**
     * @brief 每个用例前准备独立的临时缓存目录。
     */
    void init();

    /**
     * @brief 每个用例后清掉临时目录。
     */
    void cleanup();

    /**
     * @brief 正常预报：当前天气、3 天预报与请求参数都对。
     */
    void forecast_parsesCurrentAndDaily();

    /**
     * @brief WMO 代码映射与契约 §8 的图标表一致。
     */
    void iconMapping_coversContractTable();

    /**
     * @brief `is_day` 决定晴用 `sun` 还是 `moon-stars`，且请求参数必须带 `is_day`。
     */
    void iconMapping_isDayDecidesSunOrMoon();

    /**
     * @brief 未覆盖的代码映射成 cloud-question。
     */
    void iconMapping_unknownCodeFallsBackToQuestion();

    /**
     * @brief 地理编码命中：先 search 再 forecast，地名取解析结果。
     */
    void geocode_hitResolvesPlaceThenRequestsForecast();

    /**
     * @brief 地理编码未命中：报 GeocodeMiss 并显示未知图标。
     */
    void geocode_missFails();

    /**
     * @brief 服务端不响应时报 Timeout。
     */
    void timeout_reportsTimeout();

    /**
     * @brief HTTP 500 时报 HttpStatus。
     */
    void httpError_reportsStatus();

    /**
     * @brief 坏 JSON 报 MalformedResponse。
     */
    void malformedJson_reportsParseError();

    /**
     * @brief 退避序列：30、60、120 毫秒之后回到正常刷新周期。
     */
    void backoff_followsPolicyThenFallsBackToInterval();

    /**
     * @brief 停用之后不再发请求。
     */
    void disabled_sendsNoFurtherRequests();

    /**
     * @brief 失败时不重放上次缓存，只显示未知图标。
     */
    void failure_doesNotServeStaleSnapshot();

    /**
     * @brief 内存缓存新鲜时重放快照，不重复请求。
     */
    void freshMemoryCache_replaysWithoutRequest();

    /**
     * @brief 24 小时内的定位缓存可以省掉一次定位（只发预报请求）。
     */
    void cachedLocation_isUsedWithoutRelocating();

    /**
     * @brief 没有地点时发 locationRequired，且不发网络请求。
     */
    void noLocation_requestsLocationWithoutNetwork();

    /**
     * @brief 超过 24 小时的定位缓存不再使用，回到「请宿主定位」。
     */
    void expiredLocationCache_isIgnored();

    /**
     * @brief `clearCoordinates()` 同时删掉磁盘缓存，之后不会把坐标读回来。
     */
    void clearCoordinates_removesCachedLocation();
    /**
     * @brief `"纬度,经度"` 解析：中英文逗号都接受，越界与多段拒绝。
     */
    void coordinatePair_parsesLatitudeLongitude();

    /**
     * @brief 坐标超过有效期后 `hasCoordinates()` 变 false，并重新走定位。
     */
    void coordinates_expireAfterValidity();

    /**
     * @brief `clearCoordinates()` 中止在途请求，旧地点的应答不会发出快照。
     */
    void clearCoordinates_abortsInFlightRequest();

    /**
     * @brief `locationCacheHours == 0` 时关闭磁盘缓存：不用旧缓存、也不写新缓存。
     */
    void disabledLocationCache_isNotReused();

private:
    /**
     * @brief 按假服务地址拼一份端点配置。
     * @param server 假服务。
     * @param timeoutMs 单次请求超时（毫秒）。
     * @param backoffMs 退避序列（毫秒）；为空时用默认的 1/2/4 分钟。
     * @return 端点配置，缓存路径落在本用例的临时目录里。
     */
    WeatherEndpoints endpointsFor(const FakeHttpServer& server, qint32 timeoutMs = 2000,
                                  const QList<qint32>& backoffMs = QList<qint32>()) const;

    /// @brief 本用例的定位缓存路径。
    QString cacheFilePath() const;

    /// 临时目录：每个用例独立，避免缓存串味。
    std::unique_ptr<QTemporaryDir> m_tempDir;
};

void WeatherClientTest::initTestCase()
{
    qRegisterMetaType<WeatherSnapshot>("my_dock::widgets::WeatherSnapshot");
    qRegisterMetaType<WeatherError>("my_dock::widgets::WeatherError");
}

void WeatherClientTest::init()
{
    m_tempDir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_tempDir->isValid());
}

void WeatherClientTest::cleanup()
{
    m_tempDir.reset();
}

WeatherEndpoints WeatherClientTest::endpointsFor(const FakeHttpServer& server, qint32 timeoutMs,
                                                 const QList<qint32>& backoffMs) const
{
    WeatherEndpoints endpoints;
    endpoints.forecast = server.urlFor(QStringLiteral("/v1/forecast"));
    endpoints.geocoding = server.urlFor(QStringLiteral("/v1/search"));
    endpoints.timeoutMs = timeoutMs;
    if (!backoffMs.isEmpty())
    {
        endpoints.backoffMs = backoffMs;
    }
    endpoints.locationCacheFilePath = cacheFilePath();
    return endpoints;
}

QString WeatherClientTest::cacheFilePath() const
{
    if (!m_tempDir || !m_tempDir->isValid())
    {
        return QString();
    }
    return m_tempDir->filePath(QStringLiteral("location-cache.json"));
}

void WeatherClientTest::forecast_parsesCurrentAndDaily()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    WeatherClient client(endpointsFor(server));
    client.setCoordinates(31.86, 117.28, QStringLiteral("合肥"));
    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
    const WeatherSnapshot snapshot = spy.last().at(0).value<WeatherSnapshot>();
    QVERIFY(snapshot.valid);
    QCOMPARE(snapshot.iconName, QStringLiteral("sun"));
    QCOMPARE(snapshot.condition, QStringLiteral("少云"));
    QCOMPARE(snapshot.temperatureC, 21.5);
    QCOMPARE(snapshot.humidity, 62.0);
    QCOMPARE(snapshot.windKmh, 11.3);
    QCOMPARE(snapshot.place, QStringLiteral("合肥"));
    QCOMPARE(snapshot.daily.size(), 3);

    // 预报只取前 3 天：20 日雨、21 日雪、22 日雷阵雨
    QCOMPARE(snapshot.daily.at(0).date, QDate(2026, 11, 20));
    QCOMPARE(snapshot.daily.at(0).iconName, QStringLiteral("cloud-rain"));
    QCOMPARE(snapshot.daily.at(1).iconName, QStringLiteral("cloud-snow"));
    QCOMPARE(snapshot.daily.at(2).iconName, QStringLiteral("cloud-storm"));
    QCOMPARE(snapshot.daily.at(0).temperatureMaxC, 23.4);
    QCOMPARE(snapshot.daily.at(0).temperatureMinC, 13.2);

    // 请求参数必须与契约 §8 一致
    QCOMPARE(server.requestCount(), 1);
    const QUrlQuery query(server.requests().constLast());
    QCOMPARE(query.queryItemValue(QStringLiteral("latitude")), QStringLiteral("31.8600"));
    QCOMPARE(query.queryItemValue(QStringLiteral("longitude")), QStringLiteral("117.2800"));
    QVERIFY(
        query.queryItemValue(QStringLiteral("current")).contains(QStringLiteral("weather_code")));
    QVERIFY(query.queryItemValue(QStringLiteral("current"))
                .contains(QStringLiteral("relative_humidity_2m")));
    QVERIFY(query.queryItemValue(QStringLiteral("daily"))
                .contains(QStringLiteral("temperature_2m_max")));
    QCOMPARE(query.queryItemValue(QStringLiteral("timezone")), QStringLiteral("auto"));
}

void WeatherClientTest::iconMapping_coversContractTable()
{
    using my_dock::widgets::weatherIconName;
    QCOMPARE(weatherIconName(0, true), QStringLiteral("sun"));
    QCOMPARE(weatherIconName(1, true), QStringLiteral("sun"));
    QCOMPARE(weatherIconName(0, false), QStringLiteral("moon-stars"));
    QCOMPARE(weatherIconName(1, false), QStringLiteral("moon-stars"));
    QCOMPARE(weatherIconName(2, true), QStringLiteral("cloud"));
    QCOMPARE(weatherIconName(3, true), QStringLiteral("cloud"));
    QCOMPARE(weatherIconName(45, true), QStringLiteral("haze"));
    QCOMPARE(weatherIconName(48, false), QStringLiteral("haze"));
    QCOMPARE(weatherIconName(51, true), QStringLiteral("cloud-rain"));
    QCOMPARE(weatherIconName(61, true), QStringLiteral("cloud-rain"));
    QCOMPARE(weatherIconName(82, true), QStringLiteral("cloud-rain"));
    QCOMPARE(weatherIconName(66, true), QStringLiteral("cloud-rain"));
    QCOMPARE(weatherIconName(71, true), QStringLiteral("cloud-snow"));
    QCOMPARE(weatherIconName(77, true), QStringLiteral("cloud-snow"));
    QCOMPARE(weatherIconName(86, true), QStringLiteral("cloud-snow"));
    QCOMPARE(weatherIconName(95, true), QStringLiteral("cloud-storm"));
    QCOMPARE(weatherIconName(99, true), QStringLiteral("cloud-storm"));
    // 未覆盖：4、42、-1 都必须是未知图标
    QCOMPARE(weatherIconName(4, true), QStringLiteral("cloud-question"));
    QCOMPARE(weatherIconName(42, true), QStringLiteral("cloud-question"));
    QCOMPARE(weatherIconName(-1, true), QStringLiteral("cloud-question"));
}

void WeatherClientTest::iconMapping_isDayDecidesSunOrMoon()
{
    // 请求参数里必须列出 is_day：Open-Meteo 只返回请求过的变量，
    // 漏掉 is_day 会让夜间晴永远被判成白天（永远显示 sun）。
    {
        FakeHttpServer server;
        QVERIFY(server.isListening());
        server.setFixedResponse(200, dayForecastBody());

        WeatherClient client(endpointsFor(server));
        client.setCoordinates(10.0, 20.0, QStringLiteral("日城"));
        QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
        client.setEnabled(true);

        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
        const WeatherSnapshot snapshot = spy.last().at(0).value<WeatherSnapshot>();
        QVERIFY(snapshot.valid);
        QCOMPARE(snapshot.iconName, QStringLiteral("sun"));
        const QUrlQuery query(server.requests().constLast());
        QVERIFY2(query.queryItemValue(QStringLiteral("current")).contains(QStringLiteral("is_day")),
                 qPrintable(query.queryItemValue(QStringLiteral("current"))));
    }

    // 同一个晴（代码 0），is_day = 0 时必须是 moon-stars
    {
        FakeHttpServer server;
        QVERIFY(server.isListening());
        server.setFixedResponse(200, nightForecastBody());

        WeatherClient client(endpointsFor(server));
        client.setCoordinates(10.0, 20.0, QStringLiteral("夜城"));
        QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
        client.setEnabled(true);

        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
        const WeatherSnapshot snapshot = spy.last().at(0).value<WeatherSnapshot>();
        QVERIFY(snapshot.valid);
        QCOMPARE(snapshot.iconName, QStringLiteral("moon-stars"));
    }
}

void WeatherClientTest::iconMapping_unknownCodeFallsBackToQuestion()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, unknownCodeBody());

    WeatherClient client(endpointsFor(server));
    client.setCoordinates(10.0, 20.0, QStringLiteral("谜城"));
    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
    const WeatherSnapshot snapshot = spy.last().at(0).value<WeatherSnapshot>();
    QVERIFY(snapshot.valid);
    QCOMPARE(snapshot.iconName, QStringLiteral("cloud-question"));
    QCOMPARE(snapshot.daily.at(0).iconName, QStringLiteral("cloud-question"));
}

void WeatherClientTest::geocode_hitResolvesPlaceThenRequestsForecast()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setResponder(
        [](const QUrl& requestUrl)
        {
            FakeHttpServer::Response response;
            response.statusCode = 200;
            response.body = requestUrl.path().endsWith(QStringLiteral("/search")) ? geocodeHitBody()
                                                                                  : forecastBody();
            return response;
        });

    WeatherClient client(endpointsFor(server));
    WeatherSettings settings;
    settings.location = QStringLiteral("南京");
    client.setSettings(settings);
    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
    const WeatherSnapshot snapshot = spy.last().at(0).value<WeatherSnapshot>();
    QVERIFY(snapshot.valid);
    QCOMPARE(snapshot.place, QStringLiteral("南京"));

    // 两次请求：先地理编码，再用解析出的经纬度请求预报
    QCOMPARE(server.requestCount(), 2);
    const QList<QUrl> requests = server.requests();
    QVERIFY(requests.at(0).path().endsWith(QStringLiteral("/search")));
    const QUrlQuery geocodeQuery(requests.at(0));
    QCOMPARE(geocodeQuery.queryItemValue(QStringLiteral("name")), QStringLiteral("南京"));
    QCOMPARE(geocodeQuery.queryItemValue(QStringLiteral("count")), QStringLiteral("1"));
    QCOMPARE(geocodeQuery.queryItemValue(QStringLiteral("language")), QStringLiteral("zh"));

    QVERIFY(requests.at(1).path().endsWith(QStringLiteral("/forecast")));
    const QUrlQuery forecastQuery(requests.at(1));
    QCOMPARE(forecastQuery.queryItemValue(QStringLiteral("latitude")), QStringLiteral("32.0600"));
    QCOMPARE(forecastQuery.queryItemValue(QStringLiteral("longitude")), QStringLiteral("118.7900"));
}

void WeatherClientTest::geocode_missFails()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, geocodeMissBody());

    WeatherClient client(endpointsFor(server));
    WeatherSettings settings;
    settings.location = QStringLiteral("不存在的地名");
    client.setSettings(settings);
    QSignalSpy errorSpy(&client, &WeatherClient::errorOccurred);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(errorSpy.count() >= 1, 5000);
    QCOMPARE(client.lastError(), WeatherError::GeocodeMiss);
    QCOMPARE(client.currentSnapshot().valid, false);
    QCOMPARE(client.currentSnapshot().iconName, QStringLiteral("cloud-question"));
    // 地理编码失败后不应再请求预报
    QCOMPARE(server.requestCount(), 1);
}

void WeatherClientTest::timeout_reportsTimeout()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setSilent(true);

    WeatherClient client(endpointsFor(server, 150));
    client.setCoordinates(10.0, 20.0, QStringLiteral("慢城"));
    QSignalSpy errorSpy(&client, &WeatherClient::errorOccurred);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(errorSpy.count() >= 1, 5000);
    QCOMPARE(client.lastError(), WeatherError::Timeout);
    QCOMPARE(client.currentSnapshot().valid, false);
    QCOMPARE(client.currentSnapshot().iconName, QStringLiteral("cloud-question"));
}

void WeatherClientTest::httpError_reportsStatus()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(500, QByteArrayLiteral("{\"error\":true}"));

    WeatherClient client(endpointsFor(server));
    client.setCoordinates(10.0, 20.0, QStringLiteral("错城"));
    QSignalSpy errorSpy(&client, &WeatherClient::errorOccurred);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(errorSpy.count() >= 1, 5000);
    QCOMPARE(client.lastError(), WeatherError::HttpStatus);
    QVERIFY(client.currentSnapshot().iconName == QStringLiteral("cloud-question"));
}

void WeatherClientTest::malformedJson_reportsParseError()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, QByteArrayLiteral("this is not json"));

    WeatherClient client(endpointsFor(server));
    client.setCoordinates(10.0, 20.0, QStringLiteral("坏城"));
    QSignalSpy errorSpy(&client, &WeatherClient::errorOccurred);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(errorSpy.count() >= 1, 5000);
    QCOMPARE(client.lastError(), WeatherError::MalformedResponse);
}

void WeatherClientTest::backoff_followsPolicyThenFallsBackToInterval()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(500, QByteArrayLiteral("{}"));

    WeatherClient client(endpointsFor(server, 2000, QList<qint32>{30, 60, 120}));
    client.setCoordinates(10.0, 20.0, QStringLiteral("退城"));
    QSignalSpy retrySpy(&client, &WeatherClient::retryScheduled);
    client.setEnabled(true);

    // 前 3 次失败按 30/60/120 毫秒退避，第 4 次失败回到正常刷新周期（默认 30 分钟）。
    QTRY_VERIFY_WITH_TIMEOUT(retrySpy.count() >= 4, 8000);
    QCOMPARE(retrySpy.at(0).at(0).toInt(), 30);
    QCOMPARE(retrySpy.at(1).at(0).toInt(), 60);
    QCOMPARE(retrySpy.at(2).at(0).toInt(), 120);
    QCOMPARE(retrySpy.at(3).at(0).toInt(), 30 * 60 * 1000);
    QCOMPARE(client.consecutiveFailures(), 4);
}

void WeatherClientTest::disabled_sendsNoFurtherRequests()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    WeatherClient client(endpointsFor(server));
    client.setCoordinates(31.86, 117.28, QStringLiteral("合肥"));
    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
    const qsizetype requestsBeforeDisable = server.requestCount();
    QCOMPARE(requestsBeforeDisable, 1);

    client.setEnabled(false);
    QVERIFY(!client.isEnabled());
    QCOMPARE(client.consecutiveFailures(), 0);

    // 停用后即使主动 refresh() 也不能再发请求
    client.invalidate();
    client.refresh();
    client.refresh();
    QTest::qWait(300);
    QCOMPARE(server.requestCount(), requestsBeforeDisable);
}

void WeatherClientTest::failure_doesNotServeStaleSnapshot()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    WeatherClient client(endpointsFor(server));
    client.setCoordinates(31.86, 117.28, QStringLiteral("合肥"));
    QSignalSpy successSpy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);
    QTRY_VERIFY_WITH_TIMEOUT(successSpy.count() >= 1, 5000);
    QVERIFY(client.currentSnapshot().valid);

    // 服务端改成 500，作废内存缓存后强制重取：契约 §8 要求只显示未知图标
    server.setFixedResponse(500, QByteArrayLiteral("{}"));
    client.invalidate();
    QSignalSpy failureSpy(&client, &WeatherClient::snapshotChanged);
    client.refresh();

    QTRY_VERIFY_WITH_TIMEOUT(failureSpy.count() >= 1, 5000);
    const WeatherSnapshot snapshot = failureSpy.last().at(0).value<WeatherSnapshot>();
    QCOMPARE(snapshot.valid, false);
    QCOMPARE(snapshot.iconName, QStringLiteral("cloud-question"));
    QCOMPARE(client.currentSnapshot().valid, false);
    QCOMPARE(client.currentSnapshot().iconName, QStringLiteral("cloud-question"));
}

void WeatherClientTest::freshMemoryCache_replaysWithoutRequest()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    WeatherClient client(endpointsFor(server));
    client.setCoordinates(31.86, 117.28, QStringLiteral("合肥"));
    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
    QCOMPARE(server.requestCount(), 1);

    // 刷新周期内再次 refresh()：重放快照，不发请求
    QSignalSpy replaySpy(&client, &WeatherClient::snapshotChanged);
    client.refresh();
    QCOMPARE(replaySpy.count(), 1);
    QCOMPARE(replaySpy.last().at(0).value<WeatherSnapshot>().valid, true);
    QCOMPARE(server.requestCount(), 1);
}

void WeatherClientTest::cachedLocation_isUsedWithoutRelocating()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    // 先写一份「刚刚定位成功」的缓存：客户端应当直接用它请求预报
    my_dock::win::LocationCache cache{cacheFilePath()};
    my_dock::win::CachedLocation entry;
    entry.valid = true;
    entry.latitude = 31.0;
    entry.longitude = 117.0;
    entry.place = QStringLiteral("缓存城");
    entry.source = my_dock::win::LocationSource::Ip;
    entry.fetchedAtSecs = QDateTime::currentSecsSinceEpoch();
    QVERIFY(cache.saveLocation(entry));

    WeatherClient client(endpointsFor(server));
    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
    const WeatherSnapshot snapshot = spy.last().at(0).value<WeatherSnapshot>();
    QVERIFY(snapshot.valid);
    QCOMPARE(snapshot.place, QStringLiteral("缓存城"));
    QCOMPARE(server.requestCount(), 1);
    const QUrlQuery query(server.requests().constLast());
    QCOMPARE(query.queryItemValue(QStringLiteral("latitude")), QStringLiteral("31.0000"));
}

void WeatherClientTest::expiredLocationCache_isIgnored()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    // 25 小时前的定位缓存：超过 24 小时有效期，必须当作「没有地点」重新定位，
    // 而不是拿过期坐标一直算天气。
    my_dock::win::LocationCache cache{cacheFilePath()};
    my_dock::win::CachedLocation entry;
    entry.valid = true;
    entry.latitude = 1.0;
    entry.longitude = 2.0;
    entry.place = QStringLiteral("旧城");
    entry.source = my_dock::win::LocationSource::Ip;
    entry.fetchedAtSecs = QDateTime::currentSecsSinceEpoch() - 25 * 3600;
    QVERIFY(cache.saveLocation(entry));

    WeatherClient client(endpointsFor(server));
    QSignalSpy locationSpy(&client, &WeatherClient::locationRequired);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(locationSpy.count() >= 1, 2000);
    QCOMPARE(client.lastError(), WeatherError::NoLocation);
    QVERIFY(!client.hasCoordinates());
    QCOMPARE(server.requestCount(), 0);
}

void WeatherClientTest::clearCoordinates_removesCachedLocation()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    WeatherClient client(endpointsFor(server));
    client.setCoordinates(31.86, 117.28, QStringLiteral("合肥"));
    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);
    QCOMPARE(server.requestCount(), 1);

    // setCoordinates 写下的缓存必须先确认存在，否则「清掉了」这件事没有意义
    my_dock::win::CachedLocation cached;
    QVERIFY(my_dock::win::LocationCache{cacheFilePath()}.loadLocation(&cached));

    client.clearCoordinates();
    QVERIFY(!client.hasCoordinates());
    // 磁盘上的 location 键也要一起删掉，否则下一次 refresh 会把坐标读回来
    QVERIFY(!my_dock::win::LocationCache{cacheFilePath()}.loadLocation(&cached));

    QSignalSpy locationSpy(&client, &WeatherClient::locationRequired);
    client.invalidate();
    client.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(locationSpy.count() >= 1, 2000);
    QCOMPARE(client.lastError(), WeatherError::NoLocation);
    QCOMPARE(server.requestCount(), 1);
}

void WeatherClientTest::noLocation_requestsLocationWithoutNetwork()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    WeatherClient client(endpointsFor(server));
    QSignalSpy locationSpy(&client, &WeatherClient::locationRequired);
    QSignalSpy errorSpy(&client, &WeatherClient::errorOccurred);
    client.setEnabled(true);

    QTRY_VERIFY_WITH_TIMEOUT(locationSpy.count() >= 1, 2000);
    QCOMPARE(errorSpy.count(), 1);
    QCOMPARE(client.lastError(), WeatherError::NoLocation);
    QCOMPARE(client.currentSnapshot().valid, false);
    QCOMPARE(server.requestCount(), 0);
}

void WeatherClientTest::coordinatePair_parsesLatitudeLongitude()
{
    using my_dock::widgets::parseCoordinatePair;
    qreal latitude = 0.0;
    qreal longitude = 0.0;

    QVERIFY(parseCoordinatePair(QStringLiteral("31.86,117.28"), &latitude, &longitude));
    QCOMPARE(latitude, 31.86);
    QCOMPARE(longitude, 117.28);

    // 中文逗号与前后空格
    QVERIFY(parseCoordinatePair(QStringLiteral(" -33.9 ， 151.2 "), &latitude, &longitude));
    QCOMPARE(latitude, -33.9);
    QCOMPARE(longitude, 151.2);

    // 城市名、三段、非数字、越界都必须拒绝
    QVERIFY(!parseCoordinatePair(QStringLiteral("合肥"), &latitude, &longitude));
    QVERIFY(!parseCoordinatePair(QStringLiteral("1,2,3"), &latitude, &longitude));
    QVERIFY(!parseCoordinatePair(QStringLiteral("abc,def"), &latitude, &longitude));
    QVERIFY(!parseCoordinatePair(QStringLiteral("91.0,0.0"), &latitude, &longitude));
    QVERIFY(!parseCoordinatePair(QStringLiteral("0.0,-181.0"), &latitude, &longitude));
    QVERIFY(!parseCoordinatePair(QString(), &latitude, &longitude));
}

void WeatherClientTest::coordinates_expireAfterValidity()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    WeatherClient client(endpointsFor(server));
    // 测试专用：把有效期压到 1 秒，否则要等 24 小时才过期。
    WeatherClientTestApi::setLocationValiditySeconds(client, 1);
    client.setCoordinates(31.86, 117.28, QStringLiteral("合肥"));
    QVERIFY(client.hasCoordinates());

    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);

    // 有效期过了：getter 必须自己判断过期，而不是一直返回注入时的 true
    // 有效期 1 秒：等 2.2 秒确保越过边界（只断言「过期后为 false」，
    // 不断言「刚拿到快照时仍有效」——那取决于快照耗时，会随机器负载抖动）。
    QTest::qWait(2200);
    QVERIFY(!client.hasCoordinates());

    // 快照本身还在刷新周期内，先作废它，才谈得上「重新定位」
    client.invalidate();
    QSignalSpy locationSpy(&client, &WeatherClient::locationRequired);
    client.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(locationSpy.count() >= 1, 2000);
    QCOMPARE(client.lastError(), WeatherError::NoLocation);
}

void WeatherClientTest::clearCoordinates_abortsInFlightRequest()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    // 服务端永不应答：refresh() 之后请求会一直挂在途，正是要验证的场景。
    server.setSilent(true);

    WeatherClient client(endpointsFor(server, 5000));
    client.setCoordinates(31.86, 117.28, QStringLiteral("旧城"));
    QSignalSpy spy(&client, &WeatherClient::snapshotChanged);
    client.setEnabled(true);
    QTRY_VERIFY_WITH_TIMEOUT(server.requestCount() == 1, 3000);

    // 清坐标必须把在途请求也掐掉，否则旧地点的应答仍会 emit 快照
    client.clearCoordinates();
    QVERIFY(!client.hasCoordinates());
    QTest::qWait(300);
    QCOMPARE(spy.count(), 0);

    // 而且下一次 refresh 不能被「在途请求」挡住
    QSignalSpy locationSpy(&client, &WeatherClient::locationRequired);
    client.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(locationSpy.count() >= 1, 2000);
    QCOMPARE(server.requestCount(), 1);
}

void WeatherClientTest::disabledLocationCache_isNotReused()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    // 预置一份「刚刚定位成功」的缓存
    my_dock::win::LocationCache cache{cacheFilePath()};
    my_dock::win::CachedLocation entry;
    entry.valid = true;
    entry.latitude = 1.0;
    entry.longitude = 2.0;
    entry.place = QStringLiteral("旧城");
    entry.source = my_dock::win::LocationSource::Ip;
    entry.fetchedAtSecs = QDateTime::currentSecsSinceEpoch();
    QVERIFY(cache.saveLocation(entry));

    WeatherEndpoints endpoints = endpointsFor(server);
    endpoints.locationCacheHours = 0;  // 关闭定位缓存
    WeatherClient client(endpoints);
    QSignalSpy locationSpy(&client, &WeatherClient::locationRequired);
    client.setEnabled(true);

    // 0 = 不读缓存：不会拿旧城去请求预报
    QTRY_VERIFY_WITH_TIMEOUT(locationSpy.count() >= 1, 2000);
    QCOMPARE(client.lastError(), WeatherError::NoLocation);
    QCOMPARE(server.requestCount(), 0);

    // 0 = 不写缓存：注入坐标后磁盘上仍是旧条目，而不是新坐标
    client.setCoordinates(31.86, 117.28, QStringLiteral("合肥"));
    QVERIFY(client.hasCoordinates());
    my_dock::win::CachedLocation stored;
    QVERIFY(my_dock::win::LocationCache{cacheFilePath()}.loadLocation(&stored));
    QCOMPARE(stored.place, QStringLiteral("旧城"));
    QCOMPARE(stored.latitude, 1.0);
}
QTEST_GUILESS_MAIN(WeatherClientTest)

#include "tst_weatherclient.moc"
