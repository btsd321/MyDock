/**
 * @file   IpLocator.hpp
 * @brief  公网 IP 定位：可替换服务商的异步定位接口，以及基于 `QNetworkAccessManager` 的实现。
 *
 * @details
 * 契约 [docs/widget-host.md] §8 的定位优先级第 2 级：IP 定位失败才去申请系统定位。
 * 本文件把这个能力做成两层：
 * - `IpLocator`：与实现无关的接口（`locate()` / `cancel()` / `isBusy()` + 两个信号），
 *   E3 或宿主只依赖它，将来换服务商或换成离线库都不用改调用方；
 * - `HttpIpLocator`：HTTP 实现，请求一次 JSON、解析、写 `location-cache.json`（24 小时）。
 *
 * **服务商条款核实（2026-11-20，结论见下）**
 * - 默认选 **ipwho.is**（`https://ipwho.is/`）：免费端点无需 API key，HTTP/HTTPS 都可用，
 *   官方文档写明免费层「1 000 次/天/客户端 IP」且 **允许商业使用**，不要求在界面署名，
 *   也不限制缓存时长。本项目每台机器每条路径一天最多请求一次，远低于限额。
 * - 候选 **ipapi.co** 已核实但**不采用**：免费层在定价页明确写着「Suitable for testing /
 *   development，Not for production use」，而本项目的天气模块随桌面程序分发给所有用户，
 *   属于产品部署；另外其 ToS §5(v) 要求缓存「不得超过 24 小时」且「禁止任何持久副本、
 *   数据库或存档」，与本项目「写盘缓存 24 小时」的做法只在边界上勉强相容；其数据来自
 *   DB-IP（CC BY 4.0）与 IP2Location LITE，还额外带署名义务。
 * - 候选 **ip-api.com** 的免费层只提供明文 HTTP（HTTPS 需付费），桌面程序不适合发明文
 *   请求（会被中间人看到公网 IP 与省份），因此也不采用。
 *
 * @note 服务商条款变更时**只改 `defaultIpLocatorProvider()` 一处**：URL 与解析器都在它返回的
 *       `IpLocatorProvider` 里。要换服务商就再写一个解析函数并在这里返回新的 provider，
 *       `HttpIpLocator` 与所有调用方都不需要改。
 *
 * @warning `QNetworkAccessManager` 只允许出现在天气模块（`scripts/offline-check.ps1` 按模块
 *          白名单检查）：不要在本模块之外创建它。`HttpIpLocator` 的全部方法都只能在创建它的
 *          线程（宿主 GUI 线程）调用，网络读写由事件循环异步驱动，不阻塞。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QtGlobal>
#include <functional>
#include <memory>

#include "widgets/host/WidgetTypes.hpp"

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace my_dock::widgets
{
/// IP 定位请求的默认超时（毫秒），任务约定 5 秒。
inline constexpr qint32 kDefaultIpLocateTimeoutMs = 5000;

/**
 * @brief IP 定位的失败分类。
 *
 * @note 用返回值而不是异常表达失败（[docs/cpp-typle.md] 第十章）。调用方据此决定是把它当成
 *       「一次性网络问题」（可等下一轮刷新）还是「服务商不可用」（应该转去申请系统定位）。
 */
enum class IpLocateError : qint32
{
    None = 0,               ///< 成功
    Network = 1,            ///< DNS、连接失败、TLS、代理等传输层错误
    Timeout = 2,            ///< 超过 `timeoutMs` 没有响应
    HttpStatus = 3,         ///< 拿到响应但状态码不是 2xx
    MalformedResponse = 4,  ///< 响应不是 JSON、结构不对或缺经纬度
    ServiceRejected = 5,    ///< 服务商回了 `success: false`（如保留地址、限流）
    Disabled = 6            ///< 调用方主动取消，或实现不可用
};

/**
 * @brief 取失败分类的中文描述。
 * @param error 失败分类。
 * @return 面向用户的一句话；成功返回空串。
 * @note 走 `QCoreApplication::translate` 而不是某个类的 `tr()`：这是自由函数。
 */
QString ipLocateErrorMessage(IpLocateError error);

/**
 * @brief 一次 IP 定位结果（经纬度 + 地名）。
 */
struct IpLocation
{
    bool valid{false};     ///< 是否有效
    qreal latitude{0.0};   ///< 纬度（度）
    qreal longitude{0.0};  ///< 经度（度）
    QString city;          ///< 城市名（可能为空）
    QString region;        ///< 省 / 州（可能为空）
    QString country;       ///< 国家名（可能为空）
    QString place;         ///< 展示用地名：城市优先，其次省，最后国家
};

/**
 * @brief 服务商响应解析器。
 *
 * @param root 响应体解析出的 JSON 对象。
 * @param location 解析成功时写入定位结果。
 * @param error 失败时写入面向用户的细节（可为 nullptr）。
 * @return `None` 表示成功，其它值即失败分类。
 */
using IpResponseParser =
    std::function<IpLocateError(const QJsonObject& root, IpLocation* location, QString* error)>;

/**
 * @brief 一个 IP 定位服务商的完整定义：端点 + 解析器。
 *
 * @note 之所以把「URL」和「解析器」绑在一起，是因为换服务商时两者必然同时变；分开配置
 *       很容易出现「换了 URL 忘了换解析器」的静默失败。
 */
struct IpLocatorProvider
{
    QString id;               ///< 服务商标识，只用于日志
    QUrl endpoint;            ///< GET 的完整地址
    IpResponseParser parser;  ///< 响应解析器
    QString attribution;      ///< 服务商说明（文档与 `THIRD_PARTY_NOTICES.md` 用）
};

/**
 * @brief 默认服务商：ipwho.is。
 * @return URL 与解析器；条款结论见本文件顶部注释。
 * @note 换服务商只改这一处（函数体），不要散落到调用点。
 */
IpLocatorProvider defaultIpLocatorProvider();

/**
 * @brief IP 定位接口（与实现无关）。
 *
 * @note
 * - 全部方法都只在创建它的线程调用；`locate()` 立即返回，结果经信号回来。
 * - 每次 `locate()` 最多对应一个结果信号（`locationResolved` 或 `locateFailed`），不会两者都发。
 * - 命中缓存时同样**异步**发信号（排队发），因此连接可以先建立再调用 `locate()`。
 */
class IpLocator : public QObject
{
    Q_OBJECT

public:
    /// @brief 构造接口对象。
    explicit IpLocator(QObject* parent = nullptr);

    /// @brief 析构：实现类负责停掉在途请求。
    ~IpLocator() override;

    /**
     * @brief 发起一次定位。
     * @note 已在请求中时直接忽略本次调用（记 debug 日志），不会排队。
     */
    virtual void locate() = 0;

    /// @brief 取消在途请求；没有请求时无动作，也不发信号。
    virtual void cancel() = 0;

    /// @brief 是否有在途请求。
    virtual bool isBusy() const = 0;

signals:
    /**
     * @brief 定位成功。
     * @param location 结果；`valid` 恒为 true。
     */
    void locationResolved(const my_dock::widgets::IpLocation& location);

    /**
     * @brief 定位失败。
     * @param error 失败分类。
     * @param detail 面向用户的细节文本。
     */
    void locateFailed(my_dock::widgets::IpLocateError error, const QString& detail);
};

/**
 * @brief 基于 HTTP JSON 接口的 IP 定位实现。
 *
 * @details
 * `locate()` 的流程：查缓存（24 小时内且有 `ip` 来源）→ 命中就排队发结果；否则发一次 GET，
 * 超时或出错按分类发 `locateFailed`；成功则写缓存再发 `locationResolved`。
 */
class HttpIpLocator final : public IpLocator
{
    Q_OBJECT

public:
    /**
     * @brief 构造配置。
     */
    struct Config
    {
        IpLocatorProvider provider{defaultIpLocatorProvider()};  ///< 服务商（URL + 解析器）
        QString cacheFilePath;                                   ///< 缓存路径；空表示用默认路径
        qint32 timeoutMs{kDefaultIpLocateTimeoutMs};             ///< 单次请求超时（毫秒）
        bool useCache{true};                                     ///< 是否复用 24 小时内的缓存
        qint32 cacheHours{kLocationCacheHours};                  ///< 缓存有效期（小时），契约 §8
    };

    /// @brief 用默认配置构造（ipwho.is、默认缓存路径、5 秒超时、启用缓存）。
    explicit HttpIpLocator(QObject* parent = nullptr);

    /**
     * @brief 用显式配置构造，内部自建 `QNetworkAccessManager`。
     * @param config 配置。
     * @param parent 父对象。
     */
    explicit HttpIpLocator(Config config, QObject* parent = nullptr);

    /**
     * @brief 用显式配置与外部 `QNetworkAccessManager` 构造。
     * @param config 配置。
     * @param network 外部网络管理器（不接管所有权）；为 nullptr 时自建。
     * @param parent 父对象。
     * @note 用例走这个重载，把请求指到本地假服务的 `http://127.0.0.1:<port>/`。
     */
    HttpIpLocator(Config config, QNetworkAccessManager* network, QObject* parent = nullptr);

    ~HttpIpLocator() override;

    void locate() override;
    void cancel() override;
    bool isBusy() const override;

    /// @brief 当前配置（只读）。
    const Config& config() const;

    /**
     * @brief 替换服务商定义。
     * @param provider 新的 URL 与解析器。
     * @note 只影响之后的请求；在途请求按旧定义收尾。
     */
    void setProvider(const IpLocatorProvider& provider);

    /**
     * @brief 注入缓存文件路径。
     * @param filePath 绝对路径；空串表示不读写缓存。
     */
    void setCacheFilePath(QString filePath);

private:
    /**
     * @brief 处理完成的网络响应。
     * @param reply 已完成的响应对象；函数内会 `deleteLater()`。
     */
    void handleReply(QNetworkReply* reply);

    /**
     * @brief 处理超时：中止在途响应并报超时。
     */
    void handleTimeout();

    /**
     * @brief 排队发出一个失败信号。
     * @param error 失败分类。
     * @param detail 细节文本。
     * @note 缓存命中与「已在请求中」这类同步分支也要异步发信号，保证调用方的连接都已就位。
     */
    void queueFailure(IpLocateError error, const QString& detail);

    /**
     * @brief 排队发出一个成功信号。
     * @param location 结果。
     */
    void queueResolved(const IpLocation& location);

    /**
     * @brief 按缓存策略尝试命中缓存。
     * @param location 命中时写入结果。
     * @return 命中返回 true。
     */
    bool tryCached(IpLocation* location) const;

    /// 配置。
    Config m_config;

    /// 自建的网络管理器；注入外部管理器时为空。
    std::unique_ptr<QNetworkAccessManager> m_ownedNetwork;

    /// 实际使用的网络管理器（自建或外部注入）。
    QNetworkAccessManager* m_network{nullptr};

    /// 在途响应；为空表示空闲。
    QNetworkReply* m_reply{nullptr};

    /// 超时定时器（毫秒级，单次）。
    QTimer* m_timeoutTimer{nullptr};

    /// 本轮请求是否因超时被中止（用来把 `OperationCanceledError` 还原成 `Timeout`）。
    bool m_timedOut{false};
};
}  // namespace my_dock::widgets

/// 让 `QVariant` 与队列连接认识 IP 定位结果与失败分类。
Q_DECLARE_METATYPE(my_dock::widgets::IpLocation)
Q_DECLARE_METATYPE(my_dock::widgets::IpLocateError)
