/**
 * @file   WeatherWidget.cpp
 * @brief  天气小部件的生命周期与定位链：客户端启停、IP / 系统定位、快照与点击入口。
 *
 * @details
 * `WeatherWidget` 的实现按职责拆成两个编译单元（单文件 600 行上限，见 docs/cpp-typle.md）：
 * - 本文件：构造与激活、`WeatherClient` 启停、定位优先级链（手动地点 → IP → 系统定位）、
 *   快照状态与底部提示、点击命中与卸载；
 * - `WeatherWidgetUi.cpp`：布局与格式化、图标位图缓存、`paintContent()`、署名链接与
 *   「说明用途」对话框（用户可见的界面兜底）。
 *
 * 定位来源抽象 `SystemLocationSource` 与生产实现 `WinSystemLocationSource` 也在这里：
 * 前者是接口（声明在头文件），后者把调用原样转给 `win::SystemLocation`，用例注入假实现，
 * 因此单测永远不碰 WinRT。
 *
 * @note 日志一律经 `ctx->log()`（分类 `mydock.widgets.weather`）；坐标不进日志。
 *
 * @warning 契约 §8 要求「失败不显示上次缓存」：不要为「界面别闪」保留上一份快照。
 */
#include <QCoreApplication>
#include <QRect>
#include <QResizeEvent>
#include <QString>
#include <QStringView>
#include <QUrl>
#include <QtGlobal>
#include <memory>
#include <utility>

#include "widgets/host/WeatherClient.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/WeatherWidget.hpp"
#include "win/system/LocationCache.hpp"

namespace my_dock::widgets
{
SystemLocationSource::SystemLocationSource(QObject* parent) : QObject(parent)
{
}

SystemLocationSource::~SystemLocationSource() = default;

namespace
{
/**
 * @brief `SystemLocationSource` 的生产实现：把调用与信号原样转给 `win::SystemLocation`。
 *
 * @note 只做转发，不含策略：拒绝记忆、超时与 WinRT 交互都在 `win::SystemLocation` 里。
 */
class WinSystemLocationSource final : public SystemLocationSource
{
public:
    /**
     * @brief 构造并创建底层定位对象。
     * @param cacheFilePath `location-cache.json` 路径。
     * @param parent 父对象。
     */
    WinSystemLocationSource(QString cacheFilePath, QObject* parent)
        : SystemLocationSource(parent),
          m_location(std::make_unique<win::SystemLocation>(std::move(cacheFilePath), this))
    {
        connect(m_location.get(), &win::SystemLocation::locationResolved, this,
                &SystemLocationSource::locationResolved);
        connect(m_location.get(), &win::SystemLocation::locationFailed, this,
                &SystemLocationSource::locationFailed);
    }

    bool isDenied() const override
    {
        return m_location->isDenied();
    }

    bool isBusy() const override
    {
        return m_location->isBusy();
    }

    void requestLocation() override
    {
        m_location->requestLocation();
    }

    void cancel() override
    {
        m_location->cancel();
    }

    void forgetConsent() override
    {
        m_location->forgetConsent();
    }

    bool rememberDenied() override
    {
        // 用户在说明用途的对话框里拒绝：直接写缓存里的 locationConsent（契约 §8）
        const QString path = m_location->cacheFilePath();
        if (path.isEmpty())
        {
            return false;
        }
        win::LocationCache cache(path);
        return cache.saveConsent(win::LocationConsent::Denied);
    }

private:
    /// 底层 Windows 定位对象（父子树回收）
    std::unique_ptr<win::SystemLocation> m_location;
};
}  // namespace

WeatherWidget::WeatherWidget(WidgetContext* context) : WidgetWindow(nullptr)
{
    setContext(context);
    // 激活推迟到下一个事件循环轮次：构造函数里不建网络客户端、不发请求，
    // 用例因此可以在激活前注入端点与假定位实现，一次外网请求都不会发出。
    WidgetContext* source = this->context();
    if (source != nullptr)
    {
        m_activationPending = true;
        source->setTimeout(1,
                           [this]()
                           {
                               m_activationPending = false;
                               activate();
                           });
    }
}

WeatherWidget::~WeatherWidget()
{
    // 析构时先停请求：QNetworkReply 的回调可能还在队列里
    if (m_client)
    {
        m_client->setEnabled(false);
    }
    if (m_ipLocator != nullptr)
    {
        m_ipLocator->cancel();
    }
    if (m_systemLocation != nullptr)
    {
        m_systemLocation->cancel();
    }
}

WidgetWindow* WeatherWidget::create(WidgetContext* context)
{
    return new WeatherWidget(context);
}

void WeatherWidget::setEndpoints(const WeatherEndpoints& endpoints)
{
    m_endpoints = endpoints;
    if (!m_client)
    {
        return;
    }
    // 已建客户端：按新端点重建并保持启用状态（用例注入路径，正常宿主不会走这里）
    const bool wasEnabled = m_client->isEnabled();
    m_client->setEnabled(false);
    m_client.reset();
    ensureClient();
    m_client->setSettings(m_settings);
    if (wasEnabled)
    {
        m_client->setEnabled(true);
    }
}

void WeatherWidget::setIpLocator(IpLocator* locator)
{
    m_ipLocator = locator;
    m_ownedIpLocator.reset();
    if (m_ipLocator != nullptr)
    {
        connect(m_ipLocator, &IpLocator::locationResolved, this, &WeatherWidget::onIpResolved);
        connect(m_ipLocator, &IpLocator::locateFailed, this, &WeatherWidget::onIpFailed);
    }
}

void WeatherWidget::setSystemLocationSource(SystemLocationSource* source)
{
    m_systemLocation = source;
    m_ownedSystemLocation.reset();
    if (m_systemLocation != nullptr)
    {
        connect(m_systemLocation, &SystemLocationSource::locationResolved, this,
                &WeatherWidget::onSystemResolved);
        connect(m_systemLocation, &SystemLocationSource::locationFailed, this,
                &WeatherWidget::onSystemFailed);
    }
}

WeatherSnapshot WeatherWidget::currentSnapshot() const
{
    return m_snapshot;
}

QString WeatherWidget::currentIconName() const
{
    return m_snapshot.iconName;
}

QString WeatherWidget::statusText() const
{
    return m_statusText;
}

bool WeatherWidget::isClientEnabled() const
{
    return m_client != nullptr && m_client->isEnabled();
}

void WeatherWidget::applySettings(const QJsonObject& settings)
{
    m_settings = WeatherSettings::fromJson(settings);
    updateCachedStyle();
    if (!m_active)
    {
        // 还没激活：设置先存着，激活时统一应用，避免构造期发请求
        update();
        return;
    }
    if (m_client)
    {
        m_client->setSettings(m_settings);
        if (!m_client->isEnabled())
        {
            m_client->setEnabled(true);
        }
    }
    update();
}

void WeatherWidget::onSkinChanged(const render::SkinSpec& skin)
{
    Q_UNUSED(skin)  // 基类已经把配色折算进缓存，这里只需要重建字体与图标颜色
    updateCachedStyle();
}

void WeatherWidget::onDispose()
{
    // 契约 §8：移除天气实例后停止全部请求
    if (m_client)
    {
        m_client->setEnabled(false);
    }
    if (m_ipLocator != nullptr)
    {
        m_ipLocator->cancel();
    }
    if (m_systemLocation != nullptr)
    {
        m_systemLocation->cancel();
    }
    if (m_statusTimer != 0)
    {
        WidgetContext* source = context();
        if (source != nullptr)
        {
            source->clearTimer(m_statusTimer);
        }
        m_statusTimer = 0;
    }
}

void WeatherWidget::resizeEvent(QResizeEvent* event)
{
    WidgetWindow::resizeEvent(event);
    // 缩放档位变化会改窗口尺寸：字体与图标要跟着重算（绘制路径之外）
    updateCachedStyle();
}

void WeatherWidget::activate()
{
    if (m_active || isDisposed())
    {
        return;
    }
    m_active = true;
    ensureClient();
    m_client->setSettings(m_settings);
    // 契约 §8：只有存在天气实例时才联网
    m_client->setEnabled(true);
    rebuildFromSnapshot();
}

void WeatherWidget::ensureClient()
{
    if (m_client)
    {
        return;
    }
    m_client = std::make_unique<WeatherClient>(m_endpoints);
    connect(m_client.get(), &WeatherClient::snapshotChanged, this,
            &WeatherWidget::onSnapshotChanged);
    connect(m_client.get(), &WeatherClient::locationRequired, this,
            &WeatherWidget::onLocationRequired);
    connect(m_client.get(), &WeatherClient::errorOccurred, this,
            [this](const QString& message)
            {
                WidgetContext* source = context();
                if (source != nullptr)
                {
                    source->log(WidgetLogLevel::Warning,
                                QStringLiteral("天气请求失败：%1").arg(message));
                }
            });
}

void WeatherWidget::ensureIpLocator()
{
    if (m_ipLocator != nullptr)
    {
        return;
    }
    HttpIpLocator::Config config;
    config.cacheFilePath = m_endpoints.locationCacheFilePath.isEmpty()
                               ? win::LocationCache::defaultFilePath()
                               : m_endpoints.locationCacheFilePath;
    auto locator = std::make_unique<HttpIpLocator>(std::move(config));
    m_ownedIpLocator = std::move(locator);
    m_ipLocator = m_ownedIpLocator.get();
    connect(m_ipLocator, &IpLocator::locationResolved, this, &WeatherWidget::onIpResolved);
    connect(m_ipLocator, &IpLocator::locateFailed, this, &WeatherWidget::onIpFailed);
}

void WeatherWidget::ensureSystemLocation()
{
    if (m_systemLocation != nullptr)
    {
        return;
    }
    const QString cachePath = m_endpoints.locationCacheFilePath.isEmpty()
                                  ? win::LocationCache::defaultFilePath()
                                  : m_endpoints.locationCacheFilePath;
    m_ownedSystemLocation = std::make_unique<WinSystemLocationSource>(cachePath, this);
    m_systemLocation = m_ownedSystemLocation.get();
    connect(m_systemLocation, &SystemLocationSource::locationResolved, this,
            &WeatherWidget::onSystemResolved);
    connect(m_systemLocation, &SystemLocationSource::locationFailed, this,
            &WeatherWidget::onSystemFailed);
}

void WeatherWidget::onLocationRequired()
{
    if (!m_settings.location.isEmpty())
    {
        return;  // 手动地点由客户端自己解析，不需要宿主插手（契约 §8 第 1 级）
    }
    startIpLocate();
}

void WeatherWidget::startIpLocate()
{
    ensureIpLocator();
    if (m_ipLocator == nullptr || m_ipLocator->isBusy())
    {
        return;
    }
    m_ipLocator->locate();
}

void WeatherWidget::requestSystemLocation()
{
    ensureSystemLocation();
    if (m_systemLocation == nullptr)
    {
        showStatus(tr("天气不可用：系统定位不可用"));
        return;
    }
    // 契约 §8：拒绝过就不再弹窗
    if (m_userDeclined || m_systemLocation->isDenied())
    {
        showStatus(tr("天气不可用：定位已关闭，点击图标可重新申请"));
        return;
    }
    if (m_systemLocation->isBusy())
    {
        return;
    }
    if (!m_consentGranted)
    {
        if (!confirmLocationConsent())
        {
            m_userDeclined = true;
            m_systemLocation->rememberDenied();
            showStatus(tr("天气不可用：未获得定位权限，点击图标可重新申请"));
            return;
        }
        m_consentGranted = true;
    }
    m_systemLocation->requestLocation();
}

void WeatherWidget::retryLocation()
{
    // 显式入口：忘掉之前的拒绝并重走一遍定位链（契约 §8 第 3 条的「重新开启」）
    m_userDeclined = false;
    m_consentGranted = false;
    ensureSystemLocation();
    if (m_systemLocation != nullptr)
    {
        m_systemLocation->forgetConsent();
    }
    showStatus(tr("正在重新定位…"));
    if (m_client)
    {
        m_client->invalidate();
        m_client->refresh();
    }
}

void WeatherWidget::onIpResolved(const my_dock::widgets::IpLocation& location)
{
    if (m_client == nullptr || !location.valid)
    {
        return;
    }
    // 契约 §8 第 2 级：IP 定位成功即把坐标交给客户端，缓存由客户端写入
    m_client->setCoordinates(location.latitude, location.longitude, location.place,
                             win::LocationSource::Ip);
}

void WeatherWidget::onIpFailed(my_dock::widgets::IpLocateError error, const QString& detail)
{
    WidgetContext* source = context();
    if (source != nullptr)
    {
        source->log(
            WidgetLogLevel::Info,
            QStringLiteral("IP 定位失败（%1）：%2").arg(static_cast<qint32>(error)).arg(detail));
    }
    // 契约 §8 第 3 级：IP 定位失败才去申请系统定位
    requestSystemLocation();
}

void WeatherWidget::onSystemResolved(const my_dock::win::SystemPosition& position)
{
    if (m_client == nullptr || !position.valid)
    {
        return;
    }
    m_client->setCoordinates(position.latitude, position.longitude, QString(),
                             win::LocationSource::System);
}

void WeatherWidget::onSystemFailed(my_dock::win::LocationAccess access, const QString& message)
{
    WidgetContext* source = context();
    if (source != nullptr)
    {
        source->log(
            WidgetLogLevel::Info,
            QStringLiteral("系统定位失败（%1）：%2").arg(static_cast<qint32>(access)).arg(message));
    }
    // 契约 §8：定位失败只显示未知天气图标，不保留旧数据
    showStatus(tr("天气不可用：%1").arg(message));
}

void WeatherWidget::onSnapshotChanged(const my_dock::widgets::WeatherSnapshot& snapshot)
{
    m_snapshot = snapshot;
    rebuildFromSnapshot();
    update();
}

void WeatherWidget::onClicked(const QPoint& contentPos)
{
    const QRect content = contentRect();
    if (content.isEmpty())
    {
        return;
    }
    const WeatherLayout layout = computeWeatherLayout(content, scalePercent());
    // 布局矩形与 contentRect() 同一坐标系（窗口坐标），而来的是内容区相对坐标：先换算
    const QPoint hit = contentPos + content.topLeft();
    // 底部署名：点击打开 Open-Meteo 官网（契约 §8 的署名要求）
    if (layout.attributionRect.contains(hit))
    {
        openExternalUrl(QUrl(weatherAttributionUrl()));
        return;
    }
    // 失败状态下点当前图标：重新申请定位（无设置界面时的重新开启入口）
    if (!m_snapshot.valid && layout.iconRect.contains(hit))
    {
        retryLocation();
    }
}

void WeatherWidget::refreshNow()
{
    if (m_client == nullptr)
    {
        return;
    }
    m_client->invalidate();
    m_client->refresh();
}

namespace
{
/// 内置小部件的注册信息：天气是唯一联网的小部件（契约 §1、§8）。
const WidgetDescriptor s_descriptor{WidgetType::Weather, true,
                                    widgetTypeDefaultSize(WidgetType::Weather)};

/// 静态注册器：宿主不需要维护「有哪些小部件」的清单。
const WidgetRegistrar s_registrar(s_descriptor, &WeatherWidget::create);
}  // namespace
}  // namespace my_dock::widgets
