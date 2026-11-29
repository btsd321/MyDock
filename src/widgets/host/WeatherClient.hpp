/**
 * @file   WeatherClient.hpp
 * @brief  天气客户端：Open-Meteo 预报与地理编码的取数、缓存、失败退避与启用开关。
 *
 * @details
 * 契约 [docs/widget-host.md] §8 的落地：
 * - 数据源 Open-Meteo（无需 API key）：`/v1/forecast` 取当前天气与 3 天预报，
 *   `/v1/search` 把城市名换成经纬度；
 * - **只有存在天气实例时才发请求**：默认停用，宿主在添加天气小部件后调 `setEnabled(true)`，
 *   移除最后一个实例后调 `setEnabled(false)`；
 * - 刷新间隔取 `WeatherSettings::refreshMinutes`（15–180，默认 30）；失败按 1、2、4 分钟
 *   退避，之后回到正常周期；
 * - **失败不显示上次数据**：断网、超时、接口错误或定位失败时只显示未知天气图标
 *   （`cloud-question`）。内存里的预报缓存只用来省请求，失败即作废。
 *
 * 本类只负责「拿到经纬度之后的事」。定位优先级（契约 §8）由调用方串起来：
 * 1. `settings.location` 非空 → 本类自己处理（城市名走地理编码，`"纬度,经度"` 直接解析）；
 * 2. 否则用 `setCoordinates()` 注入的坐标（宿主用 `IpLocator` 或 `SystemLocation` 得到）；
 * 3. 都没有时会发 `locationRequired()`，宿主据此前去定位，再把结果 `setCoordinates()` 回来。
 *
 * 类型与解析放在别处，本文件只包含它们：
 * - `WeatherTypes.hpp`：`WeatherSnapshot` / `DailyForecast` / `unknownWeatherSnapshot()`；
 * - `WeatherConditions.hpp`：WMO 映射、中文文案、错误分类与 `"纬度,经度"` 解析；
 * - `WeatherPayload.hpp`：Open-Meteo 响应解析。
 * 调用方（E3）只 `#include "widgets/host/WeatherClient.hpp"` 就能拿到以上全部声明。
 *
 * @note
 * - 全部方法都只能在创建它的线程（宿主 GUI 线程）调用；网络请求由事件循环异步驱动，
 *   不在 GUI 线程等待。
 * - `QNetworkAccessManager` 只允许出现在天气模块（`scripts/offline-check.ps1` 白名单），
 *   本类是它的两个使用者之一（另一个是 `HttpIpLocator`）。
 * - 所有面向用户的文本走 `tr()`；署名文案**不要**在这里硬编码，用
 *   `widgets::weatherAttributionText()` / `weatherAttributionUrl()`（`WidgetTypes.hpp`）。
 * - 坐标也在 24 小时后过期（与 `location-cache.json` 同一有效期）：长驻进程不会永远拿
 *   启动时的坐标算天气，过期后会重新走「读缓存 / 请宿主定位」。
 *
 * @warning 契约要求「失败时不得显示上次缓存」：不要为了「界面别闪」把上一次成功的
 *          `WeatherSnapshot` 留作兜底，那是明确禁止的行为。
 */

#pragma once

#include <QObject>
#include <QString>
#include <QUrl>
#include <QtGlobal>
#include <memory>

#include "widgets/host/WeatherConditions.hpp"
#include "widgets/host/WeatherTypes.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "win/system/LocationCache.hpp"

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace my_dock::widgets
{
/// 天气请求的默认超时（毫秒），契约 §8：单次请求 10 秒。
inline constexpr qint32 kDefaultWeatherTimeoutMs = 10000;

/// 传给 `setTransferTimeout()` 的额外余量（毫秒）：自己的定时器负责报超时，
/// Qt 的传输超时只作兜底。
inline constexpr qint32 kWeatherTransferTimeoutGraceMs = 1000;

/**
 * @brief 天气端点的可注入配置。
 *
 * @note 用例把它指向本地 `http://127.0.0.1:<port>/...` 的假服务，并把 `backoffMs` 换成
 *       几十毫秒，这样既不访问外网，也不需要等真实的一分钟退避。
 */
struct WeatherEndpoints
{
    /// 预报端点，契约 §8。
    QUrl forecast{QStringLiteral("https://api.open-meteo.com/v1/forecast")};

    /// 地理编码端点，契约 §8。
    QUrl geocoding{QStringLiteral("https://geocoding-api.open-meteo.com/v1/search")};

    /// 单次请求超时（毫秒）。
    qint32 timeoutMs{kDefaultWeatherTimeoutMs};

    /// 失败退避序列（毫秒）。默认 1、2、4 分钟；用完之后回到正常刷新周期。
    QList<qint32> backoffMs{60 * 1000, 120 * 1000, 240 * 1000};

    /// `location-cache.json` 路径；空表示用默认路径。
    QString locationCacheFilePath;

    /// 定位缓存有效期（小时），契约 §8 默认 24。**0 表示关闭定位缓存**：不读也不写
    /// `location-cache.json`，每次启动都重新定位（与 `HttpIpLocator` 的 `isFresh(now, 0)`
    /// 口径一致）；此时注入的坐标只在本次会话内有效，不参与过期判断。
    qint32 locationCacheHours{kLocationCacheHours};
};

/**
 * @brief 天气客户端。
 *
 * @details
 * 一次典型流程：`setSettings()` → `setEnabled(true)` → 收到 `locationRequired()` 后定位 →
 * `setCoordinates()` → 收到 `snapshotChanged()` 绘制。定时器到期或调用 `refresh()` 时重复
 * 「取坐标 → 请求预报 → 解析 → 发快照」。
 */
class WeatherClient final : public QObject
{
    Q_OBJECT

public:
    /// @brief 用默认端点构造（Open-Meteo，10 秒超时，1/2/4 分钟退避）。
    explicit WeatherClient(QObject* parent = nullptr);

    /**
     * @brief 用显式端点构造，内部自建 `QNetworkAccessManager`。
     * @param endpoints 端点与超时配置。
     * @param parent 父对象。
     */
    explicit WeatherClient(WeatherEndpoints endpoints, QObject* parent = nullptr);

    /**
     * @brief 用显式端点与外部网络管理器构造。
     * @param endpoints 端点与超时配置。
     * @param network 外部网络管理器（不接管所有权）；为 nullptr 时自建。
     * @param parent 父对象。
     * @note 用例走这个重载，把请求指到本地假服务。
     */
    WeatherClient(WeatherEndpoints endpoints, QNetworkAccessManager* network,
                  QObject* parent = nullptr);

    ~WeatherClient() override;

    /**
     * @brief 启用或停用天气请求（契约 §8「只在存在天气实例时才发请求」）。
     * @param enabled 是否启用。
     * @note 停用会**立即中止**在途请求并停掉定时器，不写缓存、不发快照；启用会在缓存不新鲜时
     *       立刻请求一次。重复设置同一个值无副作用。
     */
    void setEnabled(bool enabled);

    /// @brief 是否启用。
    bool isEnabled() const;

    /**
     * @brief 应用小部件设置。
     * @param settings 设置（`location` 为空表示自动定位，`refreshMinutes` 会被夹到 15–180）。
     * @note `location` 变化会作废内存里的预报缓存、清空退避计数并在启用状态下立刻重取
     *       （新地点的首次失败不该继承旧地点的退避）；
     *       `refreshMinutes` 变化会按新周期重排定时器。
     */
    void setSettings(const WeatherSettings& settings);

    /// @brief 当前生效的设置（`refreshMinutes` 已夹到合法区间）。
    WeatherSettings settings() const;

    /**
     * @brief 注入已知坐标（IP 定位或系统定位的结果）。
     * @param latitude 纬度（度）。
     * @param longitude 经度（度）。
     * @param place 展示用地名。
     * @param source 坐标来源，写入 `location-cache.json` 以便 24 小时内复用。
     * @note 坐标非法时记 warning 并忽略（不覆盖已有坐标）。换坐标会清空退避计数并在启用状态
     *       下作废预报缓存、立刻重取。
     *       有效期与定位缓存一致（`locationCacheHours`）：过期后 `hasCoordinates()` 变 false，
     *       下一次 `refresh()` 重新走定位；`locationCacheHours == 0` 时不落盘、本次会话内有效。
     */
    void setCoordinates(qreal latitude, qreal longitude, QString place,
                        win::LocationSource source = win::LocationSource::System);

    /**
     * @brief 丢弃已注入的坐标（用户切换手动地点、或定位结果过期时用）。
     * @note 会中止在途请求并丢弃其结果（否则旧地点的应答仍会 emit 快照），同时删除
     *       `location-cache.json` 里的 `location` 条目：只清内存的话，下一次 `refresh()` 会把
     *       刚清掉的坐标从磁盘读回来，`clearCoordinates()` 形同虚设。
     */
    void clearCoordinates();

    /**
     * @brief 是否已有可用坐标。
     * @return 注入过且未过期返回 true；过期（超过 `locationCacheHours`）返回 false。
     * @note `startRefresh()` 用同一个判断，所以「过期」与「从未定位」对调用方没有区别。
     */
    bool hasCoordinates() const;

    /**
     * @brief 立即按需刷新一次。
     * @note 内存缓存仍新鲜时直接重放上次快照、不发请求；需要强制重取请先 `invalidate()`。
     *       停用状态或已有在途请求时什么都不做。
     */
    void refresh();

    /**
     * @brief 作废内存里的预报缓存。
     * @note 只影响下一次 `refresh()`，不会主动发请求。
     */
    void invalidate();

    /// @brief 最近一次发布的快照（失败时是未知天气快照）。
    WeatherSnapshot currentSnapshot() const;

    /// @brief 最近一次失败的分类；成功后被重置为 `None`。
    WeatherError lastError() const;

    /// @brief 连续失败次数；成功后归零。用来核对退避序列。
    qint32 consecutiveFailures() const;

#ifdef MYDOCK_TESTING
    /**
     * @brief 测试专用：把定位缓存与坐标有效期改成秒级，便于验证过期逻辑。
     * @param seconds 有效期（秒）；负数恢复用 `locationCacheHours`。
     * @note 只在定义 `MYDOCK_TESTING` 的目标里可见，生产代码没有这个函数，误用直接编不过。
     */
    void setLocationValiditySecondsForTesting(qint32 seconds);
#endif

signals:
    /**
     * @brief 快照变化（成功、失败为未知、或重放内存缓存时都会发）。
     * @param snapshot 最新快照；失败时 `valid == false` 且图标为 `cloud-question`。
     */
    void snapshotChanged(const my_dock::widgets::WeatherSnapshot& snapshot);

    /**
     * @brief 请求失败。
     * @param message 面向用户的中文描述。
     */
    void errorOccurred(const QString& message);

    /**
     * @brief 已排定下一次尝试。
     * @param delayMs 距离下一次尝试的毫秒数（退避值或正常刷新周期）。
     */
    void retryScheduled(qint32 delayMs);

    /**
     * @brief 需要一个地点：手动地点为空，且既没有坐标也没有可用的定位缓存。
     * @note 宿主收到后应依次尝试 IP 定位与系统定位，成功则 `setCoordinates()`。
     */
    void locationRequired();

private:
    /// 当前在途请求的阶段。
    enum class Stage : qint32
    {
        Idle = 0,   ///< 空闲
        Geocoding,  ///< 解析城市名
        Forecast    ///< 请求预报
    };

    /**
     * @brief 按当前地址与配置发起一次刷新（refresh() 的实际实现）。
     */
    void startRefresh();

    /**
     * @brief 请求地理编码。
     * @param city 城市名。
     */
    void requestGeocode(const QString& city);

    /**
     * @brief 请求预报。
     * @param latitude 纬度。
     * @param longitude 经度。
     * @param place 展示用地名。
     */
    void requestForecast(qreal latitude, qreal longitude, const QString& place);

    /**
     * @brief 发一个 GET 并挂上超时与完成回调。
     * @param url 完整地址。
     * @param stage 本请求所属阶段。
     */
    void sendRequest(const QUrl& url, Stage stage);

    /**
     * @brief 处理完成的网络响应（按阶段分发）。
     * @param reply 已完成的响应；函数内会 `deleteLater()`。
     */
    void handleReply(QNetworkReply* reply);

    /**
     * @brief 超时回调：中止在途响应，由 handleReply 报超时。
     */
    void handleTimeout();

    /**
     * @brief 发布未知天气快照（失败与「没有地点」时共用）。
     * @note 只在「上一次发布的是有效快照」或「还没发布过未知」时发信号，避免连续失败刷信号。
     */
    void publishUnknown();

    /**
     * @brief 记录一次成功：清退避、存快照、发信号、排下一次正常刷新。
     * @param snapshot 成功快照。
     */
    void handleSuccess(const WeatherSnapshot& snapshot);

    /**
     * @brief 记录一次失败：加退避、作废缓存、发未知快照与错误、排下一次尝试。
     * @param error 失败分类。
     * @param detail 面向用户的细节；空则用分类的默认文案。
     */
    void handleFailure(WeatherError error, const QString& detail);

    /**
     * @brief 排定下一次尝试。
     * @param delayMs 延迟（毫秒），至少 1 毫秒。
     */
    void scheduleNext(qint32 delayMs);

    /**
     * @brief 中止在途请求与超时定时器。
     */
    void abortCurrentRequest();

    /// @brief 正常刷新周期（毫秒），由 `refreshMinutes` 夹取后换算。
    qint32 refreshIntervalMs() const;

    /// @brief 下一次失败重试的延迟（毫秒）：退避序列用完后回到正常周期。
    qint32 nextRetryDelayMs() const;

    /// @brief 定位缓存的有效期（秒），坐标与磁盘缓存共用同一个值。
    qint64 locationCacheSeconds() const;

    /// 端点与超时配置。
    WeatherEndpoints m_endpoints;

    /// 当前设置（`refreshMinutes` 已夹到 15–180）。
    WeatherSettings m_settings;

    /// 是否启用（默认停用：契约要求先有小部件再联网）。
    bool m_enabled{false};

    /// 自建的网络管理器；注入外部管理器时为空。
    std::unique_ptr<QNetworkAccessManager> m_ownedNetwork;

    /// 实际使用的网络管理器（自建或外部注入）。
    QNetworkAccessManager* m_network{nullptr};

    /// 刷新定时器（单次，用完再排）。
    QTimer* m_refreshTimer{nullptr};

    /// 单次请求超时定时器。
    QTimer* m_timeoutTimer{nullptr};

    /// 在途响应；为空表示空闲。
    QNetworkReply* m_reply{nullptr};

    /// 在途请求所属阶段。
    Stage m_stage{Stage::Idle};

    /// 本轮请求是否因超时被中止。
    bool m_timedOut{false};

    /// 已注入的坐标是否可用。
    bool m_hasCoordinates{false};

    /// 已注入的纬度。
    qreal m_latitude{0.0};

    /// 已注入的经度。
    qreal m_longitude{0.0};

    /// 已注入的地名。
    QString m_place;

    /// 已注入坐标的过期时刻（UTC 秒）；0 表示「没有坐标」或「关闭缓存、本次会话内有效」。
    qint64 m_coordinatesExpireAtSecs{0};

    /// 测试注入的有效期覆盖值（秒）；负数表示不覆盖。生产构建里恒为 -1。
    qint32 m_locationValidityOverrideSecs{-1};

    /// 本次预报请求要用的地名（地理编码成功后替换为解析出的城市名）。
    QString m_pendingPlace;

    /// 最近一次发布的快照。
    WeatherSnapshot m_snapshot;

    /// 快照的取到时刻（UTC 秒）；0 表示没有有效缓存。
    qint64 m_snapshotFetchedAtSecs{0};

    /// 最近一次失败分类。
    WeatherError m_lastError{WeatherError::None};

    /// 连续失败次数。
    qint32 m_consecutiveFailures{0};

    /// 上一次发布的是否是有效快照（用来决定失败时是否需要刷新界面）。
    bool m_publishedValidSnapshot{false};

    /// 是否已经发布过未知天气快照。
    bool m_unknownPublished{false};
};
}  // namespace my_dock::widgets
