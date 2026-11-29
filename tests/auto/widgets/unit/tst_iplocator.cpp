/**
 * @file   tst_iplocator.cpp
 * @brief  HttpIpLocator 的单元测试：成功解析、缓存复用、超时、坏 JSON、服务端拒绝与取消。
 *
 * @details
 * 全部用例都指向 `tests/support/fakes/FakeHttpServer.hpp` 起的本地假服务，**不访问外网**；
 * 解析器用的就是生产默认的 ipwho.is 解析函数（只把端点 URL 换成本地回环地址），
 * 因此覆盖的是真实解析路径。
 *
 * @note `QTEST_GUILESS_MAIN`：不需要窗口，普通 ctest 即可跑。
 */

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QList>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>
#include <QtGlobal>
#include <memory>

#include <QtTest/QtTest>

#include "fakes/FakeHttpServer.hpp"
#include "widgets/host/IpLocator.hpp"
#include "win/system/LocationCache.hpp"

using my_dock::widgets::defaultIpLocatorProvider;
using my_dock::widgets::HttpIpLocator;
using my_dock::widgets::IpLocateError;
using my_dock::widgets::IpLocation;
using my_dock::widgets::IpLocator;
using my_dock::widgets::IpLocatorProvider;

namespace
{
/// @brief 一份结构完整的 ipwho.is 响应。
QByteArray ipWhoIsBody()
{
    return QByteArrayLiteral(R"({
        "ip": "203.0.113.7",
        "success": true,
        "type": "IPv4",
        "continent": "Asia",
        "country": "China",
        "country_code": "CN",
        "region": "Anhui Sheng",
        "city": "Hefei",
        "latitude": 31.863885,
        "longitude": 117.2808328
    })");
}

/// @brief 服务商回 `success: false`（例如保留地址）。
QByteArray serviceRejectedBody()
{
    return QByteArrayLiteral(
        R"({"ip": "10.0.0.1", "success": false, "message": "Reserved range"})");
}

/// @brief 缺经纬度的响应。
QByteArray missingCoordinatesBody()
{
    return QByteArrayLiteral(R"({"success": true, "city": "Hefei"})");
}

/**
 * @brief 把一段原始 JSON 写进定位缓存文件。
 * @param filePath 缓存文件绝对路径。
 * @param payload 文件内容。
 * @return 写盘成功返回 true。
 * @note 用来构造「手工改坏」的缓存：`LocationCache` 的写入路径只会写合法数据，
 *       坏数据只能这样造出来。
 */
bool writeRawCache(const QString& filePath, const QByteArray& payload)
{
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    return file.write(payload) == payload.size();
}
}  // namespace

/**
 * @brief HttpIpLocator 测试夹具。
 */
class IpLocatorTest : public QObject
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
     * @brief 正常响应解析出经纬度与地名，并写 24 小时缓存。
     */
    void locate_successParsesAndCaches();

    /**
     * @brief 24 小时内的缓存直接命中，不再发请求。
     */
    void locate_reusesFreshCacheWithoutRequest();

    /**
     * @brief 超过 24 小时的缓存必须重新请求。
     */
    void locate_expiredCacheRefetches();

    /**
     * @brief 服务端不响应时报 Timeout。
     */
    void locate_timeout();

    /**
     * @brief 响应不是 JSON 时报 MalformedResponse。
     */
    void locate_malformedJson();

    /**
     * @brief 缺经纬度时报 MalformedResponse。
     */
    void locate_missingCoordinates();

    /**
     * @brief `success: false` 时报 ServiceRejected。
     */
    void locate_serviceRejected();

    /**
     * @brief 非 2xx 状态码时报 HttpStatus。
     */
    void locate_httpError();

    /**
     * @brief 取消在途请求后不再发任何结果信号。
     */
    void cancel_stopsRequestWithoutSignal();

    /**
     * @brief 坏缓存（缺坐标、(0,0)、字符串坐标、越界）一律丢弃，不能顶替真实定位。
     */
    void cache_rejectsMalformedCoordinates();

private:
    /**
     * @brief 按假服务地址拼一份配置。
     * @param server 假服务。
     * @param timeoutMs 单次请求超时（毫秒）。
     * @return 配置，端点指向本地回环、解析器仍是生产默认的 ipwho.is 解析器。
     */
    HttpIpLocator::Config configFor(const FakeHttpServer& server, qint32 timeoutMs = 2000) const;

    /// @brief 本用例的定位缓存路径。
    QString cacheFilePath() const;

    /// 临时目录：每个用例独立，避免缓存串味。
    std::unique_ptr<QTemporaryDir> m_tempDir;
};

void IpLocatorTest::initTestCase()
{
    qRegisterMetaType<IpLocation>("my_dock::widgets::IpLocation");
    qRegisterMetaType<IpLocateError>("my_dock::widgets::IpLocateError");
}

void IpLocatorTest::init()
{
    m_tempDir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_tempDir->isValid());
}

void IpLocatorTest::cleanup()
{
    m_tempDir.reset();
}

HttpIpLocator::Config IpLocatorTest::configFor(const FakeHttpServer& server, qint32 timeoutMs) const
{
    HttpIpLocator::Config config;
    IpLocatorProvider provider = defaultIpLocatorProvider();
    provider.endpoint = server.urlFor(QStringLiteral("/"));
    config.provider = provider;
    config.cacheFilePath = cacheFilePath();
    config.timeoutMs = timeoutMs;
    return config;
}

QString IpLocatorTest::cacheFilePath() const
{
    if (!m_tempDir || !m_tempDir->isValid())
    {
        return QString();
    }
    return m_tempDir->filePath(QStringLiteral("location-cache.json"));
}

void IpLocatorTest::locate_successParsesAndCaches()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, ipWhoIsBody());

    HttpIpLocator locator(configFor(server));
    QSignalSpy resolvedSpy(&locator, &IpLocator::locationResolved);
    QSignalSpy failedSpy(&locator, &IpLocator::locateFailed);
    locator.locate();

    QTRY_VERIFY_WITH_TIMEOUT(resolvedSpy.count() >= 1, 5000);
    QCOMPARE(failedSpy.count(), 0);
    const IpLocation location = resolvedSpy.last().at(0).value<IpLocation>();
    QVERIFY(location.valid);
    QCOMPARE(location.latitude, 31.863885);
    QCOMPARE(location.longitude, 117.2808328);
    QCOMPARE(location.city, QStringLiteral("Hefei"));
    QCOMPARE(location.place, QStringLiteral("Hefei"));
    QCOMPARE(server.requestCount(), 1);

    // 成功后必须写缓存，且来源是 ip（只有 ip 来源才能被 IpLocator 复用）
    my_dock::win::LocationCache cache{cacheFilePath()};
    my_dock::win::CachedLocation cached;
    QVERIFY(cache.loadLocation(&cached));
    QCOMPARE(cached.source, my_dock::win::LocationSource::Ip);
    QCOMPARE(cached.latitude, 31.863885);
    QCOMPARE(cached.place, QStringLiteral("Hefei"));
}

void IpLocatorTest::locate_reusesFreshCacheWithoutRequest()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, ipWhoIsBody());

    {
        HttpIpLocator locator(configFor(server));
        QSignalSpy resolvedSpy(&locator, &IpLocator::locationResolved);
        locator.locate();
        QTRY_VERIFY_WITH_TIMEOUT(resolvedSpy.count() >= 1, 5000);
    }
    QCOMPARE(server.requestCount(), 1);
    server.resetRequests();

    // 第二个实例读到刚写下的缓存：直接出结果，不再发请求
    HttpIpLocator cached(configFor(server));
    QSignalSpy cachedSpy(&cached, &IpLocator::locationResolved);
    cached.locate();
    QTRY_VERIFY_WITH_TIMEOUT(cachedSpy.count() >= 1, 2000);
    QCOMPARE(server.requestCount(), 0);
    QCOMPARE(cachedSpy.last().at(0).value<IpLocation>().place, QStringLiteral("Hefei"));
}

void IpLocatorTest::locate_expiredCacheRefetches()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, ipWhoIsBody());

    // 写入一份 25 小时前的缓存：超过 24 小时有效期，必须重新请求
    my_dock::win::LocationCache cache{cacheFilePath()};
    my_dock::win::CachedLocation entry;
    entry.valid = true;
    entry.latitude = 1.0;
    entry.longitude = 2.0;
    entry.place = QStringLiteral("旧城");
    entry.source = my_dock::win::LocationSource::Ip;
    entry.fetchedAtSecs = QDateTime::currentSecsSinceEpoch() - 25 * 3600;
    QVERIFY(cache.saveLocation(entry));

    HttpIpLocator locator(configFor(server));
    QSignalSpy resolvedSpy(&locator, &IpLocator::locationResolved);
    locator.locate();
    QTRY_VERIFY_WITH_TIMEOUT(resolvedSpy.count() >= 1, 5000);
    QCOMPARE(server.requestCount(), 1);
    // 结果来自网络而不是过期缓存
    QCOMPARE(resolvedSpy.last().at(0).value<IpLocation>().place, QStringLiteral("Hefei"));
}

void IpLocatorTest::locate_timeout()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setSilent(true);

    HttpIpLocator locator(configFor(server, 150));
    QSignalSpy failedSpy(&locator, &IpLocator::locateFailed);
    locator.locate();

    QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() >= 1, 5000);
    QCOMPARE(failedSpy.last().at(0).value<IpLocateError>(), IpLocateError::Timeout);
    QVERIFY(!locator.isBusy());
}

void IpLocatorTest::locate_malformedJson()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, QByteArrayLiteral("<html>not json</html>"));

    HttpIpLocator locator(configFor(server));
    QSignalSpy failedSpy(&locator, &IpLocator::locateFailed);
    locator.locate();

    QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() >= 1, 5000);
    QCOMPARE(failedSpy.last().at(0).value<IpLocateError>(), IpLocateError::MalformedResponse);
}

void IpLocatorTest::locate_missingCoordinates()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, missingCoordinatesBody());

    HttpIpLocator locator(configFor(server));
    QSignalSpy failedSpy(&locator, &IpLocator::locateFailed);
    locator.locate();

    QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() >= 1, 5000);
    QCOMPARE(failedSpy.last().at(0).value<IpLocateError>(), IpLocateError::MalformedResponse);
    // 失败不写缓存
    QVERIFY(!my_dock::win::LocationCache(cacheFilePath()).loadLocation(nullptr));
}

void IpLocatorTest::locate_serviceRejected()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, serviceRejectedBody());

    HttpIpLocator locator(configFor(server));
    QSignalSpy failedSpy(&locator, &IpLocator::locateFailed);
    locator.locate();

    QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() >= 1, 5000);
    QCOMPARE(failedSpy.last().at(0).value<IpLocateError>(), IpLocateError::ServiceRejected);
    QVERIFY(!failedSpy.last().at(1).toString().isEmpty());
}

void IpLocatorTest::locate_httpError()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(503, QByteArrayLiteral("{}"));

    HttpIpLocator locator(configFor(server));
    QSignalSpy failedSpy(&locator, &IpLocator::locateFailed);
    locator.locate();

    QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() >= 1, 5000);
    QCOMPARE(failedSpy.last().at(0).value<IpLocateError>(), IpLocateError::HttpStatus);
}

void IpLocatorTest::cancel_stopsRequestWithoutSignal()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setSilent(true);

    HttpIpLocator locator(configFor(server, 5000));
    QSignalSpy resolvedSpy(&locator, &IpLocator::locationResolved);
    QSignalSpy failedSpy(&locator, &IpLocator::locateFailed);
    locator.locate();
    QVERIFY(locator.isBusy());

    locator.cancel();
    QVERIFY(!locator.isBusy());
    QTest::qWait(300);
    QCOMPARE(resolvedSpy.count(), 0);
    QCOMPARE(failedSpy.count(), 0);
}

void IpLocatorTest::cache_rejectsMalformedCoordinates()
{
    const QByteArray stamp = QByteArray::number(QDateTime::currentSecsSinceEpoch());
    const QList<QByteArray> payloads = {
        // (0,0)：缺字段时 toDouble() 的默认值，最容易被当成有效坐标
        QByteArrayLiteral(R"({"version":1,"location":{"lat":0,"lon":0,"place":"zero",)") +
            QByteArrayLiteral(R"("source":"ip","fetchedAt":)") + stamp + QByteArrayLiteral("}}"),
        // 缺经纬度
        QByteArrayLiteral(R"({"version":1,"location":{"place":"none",)") +
            QByteArrayLiteral(R"("source":"ip","fetchedAt":)") + stamp + QByteArrayLiteral("}}"),
        // 字符串形式的坐标
        QByteArrayLiteral(R"({"version":1,"location":{"lat":"31.8","lon":"117.2",)") +
            QByteArrayLiteral(R"("source":"ip","fetchedAt":)") + stamp + QByteArrayLiteral("}}"),
        // 越界坐标
        QByteArrayLiteral(R"({"version":1,"location":{"lat":95,"lon":181,)") +
            QByteArrayLiteral(R"("source":"ip","fetchedAt":)") + stamp + QByteArrayLiteral("}}"),
    };

    for (const QByteArray& payload : payloads)
    {
        QVERIFY(writeRawCache(cacheFilePath(), payload));
        my_dock::win::CachedLocation cached;
        QVERIFY(!my_dock::win::LocationCache{cacheFilePath()}.loadLocation(&cached));
        QVERIFY(!cached.valid);
    }

    // 写路径同样要拒绝 (0,0)：不能写进一条自己都读不出来的缓存
    my_dock::win::CachedLocation zero;
    zero.valid = true;
    zero.latitude = 0.0;
    zero.longitude = 0.0;
    zero.place = QStringLiteral("zero");
    zero.source = my_dock::win::LocationSource::Ip;
    zero.fetchedAtSecs = QDateTime::currentSecsSinceEpoch();
    QVERIFY(my_dock::win::LocationCache{cacheFilePath()}.saveLocation(zero));
    my_dock::win::CachedLocation reloaded;
    QVERIFY(!my_dock::win::LocationCache{cacheFilePath()}.loadLocation(&reloaded));

    // 坏缓存不能让真实定位被跳过：仍然要发一次网络请求并拿到结果
    QVERIFY(writeRawCache(cacheFilePath(), payloads.at(0)));
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, ipWhoIsBody());

    HttpIpLocator locator(configFor(server));
    QSignalSpy resolvedSpy(&locator, &IpLocator::locationResolved);
    locator.locate();
    QTRY_VERIFY_WITH_TIMEOUT(resolvedSpy.count() >= 1, 5000);
    QCOMPARE(server.requestCount(), 1);
    QCOMPARE(resolvedSpy.last().at(0).value<IpLocation>().place, QStringLiteral("Hefei"));
}

QTEST_GUILESS_MAIN(IpLocatorTest)

#include "tst_iplocator.moc"
