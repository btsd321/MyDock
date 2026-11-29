/**
 * @file   tst_weatherwidget.cpp
 * @brief  `WeatherWidget` 的单元测试：定位优先级链、失败显示、署名点击与卸载停请求。
 *
 * @details
 * 覆盖契约 [docs/widget-host.md](../../../../docs/widget-host.md) §7 的 `weather` 一行与 §8：
 * - 纯逻辑：图标资源路径、温度格式化、布局（署名贴在底部）与 3 天预报分列；
 * - 成功取数：图标 / 温度 / 3 天预报 / 地点名都来自假服务，底部署名可点击打开官网；
 * - 失败与断网：只显示 `cloud-question`，**不显示上次缓存的数据**；
 * - 手动地点优先于 IP 定位（此时一次 IP 请求都不该发）；
 * - IP 定位失败 → 弹说明用途的对话框 → 申请系统定位 → 成功则用系统坐标取数；
 * - 用户拒绝：记住选择、不再弹窗、不再请求系统定位；
 * - `onDispose()` 停掉客户端（`setEnabled(false)` 之后不再发请求）。
 *
 * @note 全部网络请求都指向 `tests/support/fakes/FakeHttpServer.hpp` 起的本地回环假服务；IP 与系统
 * 定位都用注入的假实现，因此用例**不访问外网**、也不申请真实的 Windows 定位权限。
 * GUI 用例默认跳过，需要 `MYDOCK_GUI_TESTS=1`。
 */

#include <QApplication>
#include <QEvent>
#include <QHash>
#include <QJsonObject>
#include <QPoint>
#include <QRect>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QtTest>

#include "WeatherWidgetTestFakes.hpp"
#include "fakes/FakeHttpServer.hpp"
#include "render/SkinLoader.hpp"
#include "widgets/host/IpLocator.hpp"
#include "widgets/host/WeatherClient.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/items/WeatherWidget.hpp"
#include "win/system/SystemLocation.hpp"

class QNetworkAccessManager;

using my_dock::render::SkinSpec;
using my_dock::widgets::IpLocateError;
using my_dock::widgets::IpLocation;
using my_dock::widgets::IpLocator;
using my_dock::widgets::SystemLocationSource;
using my_dock::widgets::WeatherEndpoints;
using my_dock::widgets::WeatherSettings;
using my_dock::widgets::WeatherSnapshot;
using my_dock::widgets::WeatherWidget;
using my_dock::widgets::WidgetContext;
using my_dock::widgets::WidgetLogLevel;
using my_dock::widgets::WidgetStorage;
using my_dock::widgets::WidgetTimerId;
using my_dock::widgets::WidgetType;
using my_dock::win::LocationAccess;
using my_dock::win::SystemPosition;

/**
 * @brief `WeatherWidget` 测试夹具。
 */
class WeatherWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    /// GUI 用例默认跳过；同时准备每个用例的临时目录
    void initTestCase();

    /// 每个用例前准备独立的定位缓存目录
    void init();

    /// 每个用例后清掉临时目录
    void cleanup();

    /// 图标资源路径按契约拼成 `:/icons/ui/<name>.svg`
    void iconPath_buildsUiResourcePath();

    /// 温度格式化：整数四舍五入，非法值显示 --
    void formatTemperature_roundsAndFallsBack();

    /// 布局：署名固定在底部，图标在左上，预报块在署名之上
    void layout_pinsAttributionToBottom();

    /// 3 天预报分列：三等分且不越界
    void layout_forecastColumnsSplitEvenly();

    /// 成功取数：图标 / 温度 / 3 天预报 / 地点名，署名可点击打开官网
    void success_showsSnapshotAndAttributionLink();

    /// 失败：只显示 cloud-question，不显示上次缓存的数据
    void failure_showsUnknownIconWithoutStaleData();

    /// 手动地点优先：一次 IP 请求都不发，先地理编码再取预报
    void manualLocation_takesPriorityOverIp();

    /// IP 失败 → 弹说明用途的对话框 → 系统定位成功后使用其坐标
    void ipFailure_requestsSystemLocationAfterConsent();

    /// 用户拒绝：不再弹窗、不再请求系统定位（刷新一轮也一样）
    void denied_neverPromptsAgain();

    /// onDispose() 停掉客户端，之后不再发请求
    void dispose_stopsClient();

private:
    /// @brief 本用例的定位缓存路径。
    QString cacheFilePath() const;

    /// @brief 按假服务地址拼一份端点配置。
    WeatherEndpoints endpointsFor(const FakeHttpServer& server) const;

    /// 临时目录：每个用例独立，避免定位缓存串味
    std::unique_ptr<QTemporaryDir> m_tempDir;
};

void WeatherWidgetTest::initTestCase()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; set MYDOCK_GUI_TESTS=1 to run");
    }
    qRegisterMetaType<WeatherSnapshot>("my_dock::widgets::WeatherSnapshot");
}

void WeatherWidgetTest::init()
{
    m_tempDir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_tempDir->isValid());
}

void WeatherWidgetTest::cleanup()
{
    m_tempDir.reset();
}

QString WeatherWidgetTest::cacheFilePath() const
{
    if (!m_tempDir || !m_tempDir->isValid())
    {
        return QString();
    }
    return m_tempDir->filePath(QStringLiteral("location-cache.json"));
}

WeatherEndpoints WeatherWidgetTest::endpointsFor(const FakeHttpServer& server) const
{
    WeatherEndpoints endpoints;
    endpoints.forecast = server.urlFor(QStringLiteral("/v1/forecast"));
    endpoints.geocoding = server.urlFor(QStringLiteral("/v1/search"));
    endpoints.locationCacheFilePath = cacheFilePath();
    return endpoints;
}

void WeatherWidgetTest::iconPath_buildsUiResourcePath()
{
    using my_dock::widgets::weatherIconResourcePath;
    QCOMPARE(weatherIconResourcePath(QStringLiteral("sun")), QStringLiteral(":/icons/ui/sun.svg"));
    QCOMPARE(weatherIconResourcePath(QStringLiteral("cloud-rain")),
             QStringLiteral(":/icons/ui/cloud-rain.svg"));
    // 空名字退回未知天气图标
    QCOMPARE(weatherIconResourcePath(QString()), QStringLiteral(":/icons/ui/cloud-question.svg"));
}

void WeatherWidgetTest::formatTemperature_roundsAndFallsBack()
{
    using my_dock::widgets::formatTemperature;
    using my_dock::widgets::formatTemperatureRange;
    QCOMPARE(formatTemperature(21.4), QStringLiteral("21°"));
    QCOMPARE(formatTemperature(21.5), QStringLiteral("22°"));
    QCOMPARE(formatTemperature(-3.2), QStringLiteral("-3°"));
    QCOMPARE(formatTemperature(qQNaN()), QStringLiteral("--"));
    QCOMPARE(formatTemperatureRange(23.4, 13.2), QStringLiteral("23°/13°"));
}

void WeatherWidgetTest::layout_pinsAttributionToBottom()
{
    const QRect content(0, 0, 276, 196);
    const my_dock::widgets::WeatherLayout layout =
        my_dock::widgets::computeWeatherLayout(content, 100);
    QVERIFY(content.contains(layout.iconRect));
    QVERIFY(content.contains(layout.attributionRect));
    // 署名贴在内容区底部，且在预报块下方
    QCOMPARE(layout.attributionRect.bottom(), content.bottom());
    QVERIFY(layout.attributionRect.top() >= layout.forecastRect.bottom());
    QVERIFY(layout.iconRect.top() == content.top());
    QVERIFY(layout.iconRect.left() == content.left());
    // 温度在图标右侧
    QVERIFY(layout.temperatureRect.left() > layout.iconRect.right());

    // 缩放档位放大后图标也跟着变大
    const my_dock::widgets::WeatherLayout big =
        my_dock::widgets::computeWeatherLayout(QRect(0, 0, 552, 392), 200);
    QVERIFY(big.iconRect.width() > layout.iconRect.width());
}

void WeatherWidgetTest::layout_forecastColumnsSplitEvenly()
{
    const QRect forecast(0, 100, 300, 60);
    const QRect first = my_dock::widgets::weatherForecastColumn(forecast, 0, 3);
    const QRect second = my_dock::widgets::weatherForecastColumn(forecast, 1, 3);
    const QRect third = my_dock::widgets::weatherForecastColumn(forecast, 2, 3);
    QVERIFY(!first.isEmpty() && !second.isEmpty() && !third.isEmpty());
    QCOMPARE(first.left(), forecast.left());
    QCOMPARE(third.right(), forecast.right());
    QVERIFY(second.left() > first.right());
    QVERIFY(third.left() > second.right());
    QCOMPARE(first.width() + second.width() + third.width(), forecast.width());
    // 越界列号返回空矩形
    QVERIFY(my_dock::widgets::weatherForecastColumn(forecast, 3, 3).isEmpty());
    QVERIFY(my_dock::widgets::weatherForecastColumn(forecast, 0, 0).isEmpty());
}

void WeatherWidgetTest::success_showsSnapshotAndAttributionLink()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    FakeIpLocator ipLocator;
    IpLocation location;
    location.valid = true;
    location.latitude = 31.86;
    location.longitude = 117.28;
    location.place = QStringLiteral("合肥");
    ipLocator.setResult(location);
    FakeSystemLocation systemLocation;

    FakeContext context;
    TestWeatherWidget widget(&context);
    widget.setEndpoints(endpointsFor(server));
    widget.setIpLocator(&ipLocator);
    widget.setSystemLocationSource(&systemLocation);

    QTRY_VERIFY_WITH_TIMEOUT(widget.currentSnapshot().valid, 5000);
    QCOMPARE(widget.currentIconName(), QStringLiteral("sun"));
    QCOMPARE(widget.currentSnapshot().temperatureC, 21.5);
    QCOMPARE(widget.currentSnapshot().humidity, 62.0);
    QCOMPARE(widget.currentSnapshot().windKmh, 11.3);
    QCOMPARE(widget.currentSnapshot().place, QStringLiteral("合肥"));
    QCOMPARE(widget.currentSnapshot().daily.size(), 3);
    QVERIFY(widget.isClientEnabled());

    // 底部署名：点击打开 Open-Meteo 官网
    const my_dock::widgets::WeatherLayout layout =
        my_dock::widgets::computeWeatherLayout(widget.contentRect(), widget.scalePercent());
    clickAt(&widget, layout.attributionRect.center());
    QCOMPARE(widget.openUrlCount, 1);
    QCOMPARE(widget.lastOpenedUrl.toString(), my_dock::widgets::weatherAttributionUrl());
}

void WeatherWidgetTest::failure_showsUnknownIconWithoutStaleData()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(500, QByteArrayLiteral("{}"));

    FakeIpLocator ipLocator;
    IpLocation location;
    location.valid = true;
    location.latitude = 31.86;
    location.longitude = 117.28;
    location.place = QStringLiteral("合肥");
    ipLocator.setResult(location);
    FakeSystemLocation systemLocation;

    FakeContext context;
    TestWeatherWidget widget(&context);
    widget.setEndpoints(endpointsFor(server));
    widget.setIpLocator(&ipLocator);
    widget.setSystemLocationSource(&systemLocation);

    // 先等一次请求发生并失败（失败详情走 ctx->log，界面只显示未知天气）
    QTRY_VERIFY_WITH_TIMEOUT(server.requestCount() >= 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!context.logs().filter(QStringLiteral("失败")).isEmpty(), 5000);
    QCOMPARE(widget.currentSnapshot().valid, false);
    QCOMPARE(widget.currentIconName(), QStringLiteral("cloud-question"));
    QCOMPARE(widget.currentSnapshot().daily.size(), 0);
    QCOMPARE(widget.currentSnapshot().place, QString());
}

void WeatherWidgetTest::manualLocation_takesPriorityOverIp()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setResponder(
        [](const QUrl& requestUrl)
        {
            FakeHttpServer::Response response;
            response.statusCode = 200;
            response.body = requestUrl.path().endsWith(QStringLiteral("/search")) ? geocodeBody()
                                                                                  : forecastBody();
            return response;
        });

    FakeIpLocator ipLocator;
    // IP 定位故意设成「会成功」：只要它被调用就说明优先级错了
    IpLocation location;
    location.valid = true;
    location.latitude = 1.0;
    location.longitude = 2.0;
    location.place = QStringLiteral("错误的地点");
    ipLocator.setResult(location);
    FakeSystemLocation systemLocation;

    FakeContext context(QJsonObject{{QStringLiteral("location"), QStringLiteral("南京")}});
    TestWeatherWidget widget(&context);
    widget.setEndpoints(endpointsFor(server));
    widget.setIpLocator(&ipLocator);
    widget.setSystemLocationSource(&systemLocation);

    QTRY_VERIFY_WITH_TIMEOUT(widget.currentSnapshot().valid, 5000);
    QCOMPARE(widget.currentSnapshot().place, QStringLiteral("南京"));
    QCOMPARE(ipLocator.locateCount(), 0);
    QCOMPARE(systemLocation.requestCount(), 0);
    QCOMPARE(server.requestCount(), 2);
    QVERIFY(server.requests().at(0).path().endsWith(QStringLiteral("/search")));
    const QUrlQuery forecastQuery(server.requests().at(1));
    QCOMPARE(forecastQuery.queryItemValue(QStringLiteral("latitude")), QStringLiteral("32.0600"));
}

void WeatherWidgetTest::ipFailure_requestsSystemLocationAfterConsent()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    FakeIpLocator ipLocator;
    ipLocator.setFailure(IpLocateError::Network, QStringLiteral("IP 定位不可用"));
    FakeSystemLocation systemLocation;
    SystemPosition position;
    position.valid = true;
    position.latitude = 31.86;
    position.longitude = 117.28;
    systemLocation.setPosition(position);

    FakeContext context;
    TestWeatherWidget widget(&context);
    widget.consentAnswer = true;
    widget.setEndpoints(endpointsFor(server));
    widget.setIpLocator(&ipLocator);
    widget.setSystemLocationSource(&systemLocation);

    QTRY_VERIFY_WITH_TIMEOUT(widget.currentSnapshot().valid, 5000);
    // 契约 §8：IP 失败后先弹说明用途的对话框，再申请系统定位
    QCOMPARE(widget.promptCount, 1);
    QCOMPARE(systemLocation.requestCount(), 1);
    QVERIFY(ipLocator.locateCount() >= 1);
    // 取数用的是系统定位给的坐标
    const QUrlQuery query(server.requests().constLast());
    QCOMPARE(query.queryItemValue(QStringLiteral("latitude")), QStringLiteral("31.8600"));
    QCOMPARE(query.queryItemValue(QStringLiteral("longitude")), QStringLiteral("117.2800"));
}

void WeatherWidgetTest::denied_neverPromptsAgain()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    FakeIpLocator ipLocator;
    ipLocator.setFailure(IpLocateError::Timeout, QStringLiteral("IP 定位超时"));
    FakeSystemLocation systemLocation;

    FakeContext context;
    TestWeatherWidget widget(&context);
    widget.consentAnswer = false;  // 用户在对话框里点了「不允许」
    widget.setEndpoints(endpointsFor(server));
    widget.setIpLocator(&ipLocator);
    widget.setSystemLocationSource(&systemLocation);

    QTRY_COMPARE_WITH_TIMEOUT(widget.promptCount, qint32(1), 5000);
    QCOMPARE(systemLocation.requestCount(), 0);
    QCOMPARE(widget.currentSnapshot().valid, false);
    QVERIFY(!widget.statusText().isEmpty());
    QVERIFY(systemLocation.isDenied());

    // 再刷新一轮：不得再次弹窗，也不得再申请系统定位
    const qint32 promptsBefore = widget.promptCount;
    widget.refreshNow();
    QTest::qWait(300);
    QCOMPARE(widget.promptCount, promptsBefore);
    QCOMPARE(systemLocation.requestCount(), 0);
}

void WeatherWidgetTest::dispose_stopsClient()
{
    FakeHttpServer server;
    QVERIFY(server.isListening());
    server.setFixedResponse(200, forecastBody());

    FakeIpLocator ipLocator;
    IpLocation location;
    location.valid = true;
    location.latitude = 31.86;
    location.longitude = 117.28;
    location.place = QStringLiteral("合肥");
    ipLocator.setResult(location);
    FakeSystemLocation systemLocation;

    FakeContext context;
    TestWeatherWidget widget(&context);
    widget.setEndpoints(endpointsFor(server));
    widget.setIpLocator(&ipLocator);
    widget.setSystemLocationSource(&systemLocation);

    QTRY_VERIFY_WITH_TIMEOUT(widget.currentSnapshot().valid, 5000);
    QVERIFY(widget.isClientEnabled());

    widget.dispose();
    QVERIFY(widget.isDisposed());
    // 契约 §8：移除天气实例后停止全部请求
    QVERIFY(!widget.isClientEnabled());

    const qsizetype requestsBefore = server.requestCount();
    widget.refreshNow();
    QTest::qWait(300);
    QCOMPARE(server.requestCount(), requestsBefore);
}

QTEST_MAIN(WeatherWidgetTest)

#include "tst_weatherwidget.moc"
