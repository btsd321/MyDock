/**
 * @file   LocationCache.hpp
 * @brief  定位缓存 `location-cache.json` 的读写：坐标、来源、抓取时间与系统定位许可。
 *
 * @details
 * 契约 [docs/widget-host.md] §5 规定 `location-cache.json` 与 `widgets.json` 同目录、只由宿主
 * 读写；§8 规定定位结果缓存 24 小时、用户拒绝系统定位后记 `locationConsent: "denied"`。
 * 文件里放两块互不相干的状态：
 * - `location`：一次定位结果（`lat` / `lon` / `place` / `source` / `fetchedAt`），由
 *   `widgets::HttpIpLocator` 与 `widgets::WeatherClient` 维护；
 * - `locationConsent`：系统定位的许可记忆（`granted` / `denied`），由 `win::SystemLocation`
 *   维护。
 *
 * 文件里有**三个写者**，各自只改自己的键：
 * - `location` 由 `widgets::HttpIpLocator`（IP 结果，`source = ip`）与
 *   `widgets::WeatherClient`（宿主注入的坐标，`source` 取传入值）写；
 * - `locationConsent` 只由 `win::SystemLocation` 写。
 *
 * 每个写者保存时都是「读整份文件 → 只改自己那个键 → `QSaveFile` 原子写回」，因此三处
 * 交错保存不会互相丢字段。代价是它不是事务性的：如果两个写者恰好在同一瞬间各写一次，
 * 后写的会带上自己读到的旧值。实际调用点都在 GUI 线程事件循环里、间隔以小时计，
 * 这个代价可以接受；若将来要跨线程写，必须改成单一写者 + 消息队列。
 *
 * @note
 * - 纯 QtCore，没有任何 Win32 调用。放在 `src/win/` 是因为读者之一是 `win::SystemLocation`，
 *   而依赖方向只允许 `widgets → win`，不允许反向；这样 `widgets::IpLocator` 可以包含本文件。
 * - 写入一律 `QSaveFile` 原子替换，断电或崩溃不会留下半个 JSON。
 * - 时间戳统一存 **UTC 秒**（`QDateTime::currentSecsSinceEpoch()`），跨时区与夏令时不会漂。
 * - 过期判断把 `maxAgeSecs` 作为参数传入，而不是在这里写死 24 小时：`kLocationCacheHours`
 *   属于 `widgets/WidgetTypes.hpp` 的契约常量，`win` 层不反向依赖 `widgets`。
 *
 * @warning 这里只缓存**定位**，不缓存天气。契约 §8 要求断网、超时或接口出错时不得显示上次
 *          缓存的数据，天气缓存只在内存里、失败即作废。
 */

#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <QtMath>

namespace my_dock::win
{
/// `location-cache.json` 的结构版本；字段结构变化时递增。
inline constexpr qint32 kLocationCacheVersion = 1;

/// 缓存文件读取上限（字节）。正常内容不到 1 KiB，这个上限只用来挡住被改坏的巨型文件。
inline constexpr qint32 kLocationCacheMaxBytes = 64 * 1024;

/// 纬度合法区间下限（度）。
inline constexpr qreal kMinLatitudeDegrees = -90.0;

/// 纬度合法区间上限（度）。
inline constexpr qreal kMaxLatitudeDegrees = 90.0;

/// 经度合法区间下限（度）。
inline constexpr qreal kMinLongitudeDegrees = -180.0;

/// 经度合法区间上限（度）。
inline constexpr qreal kMaxLongitudeDegrees = 180.0;

/**
 * @brief 判断坐标是否落在合法区间内。
 * @param latitude 纬度（度）。
 * @param longitude 经度（度）。
 * @return 两个值都是有限数且落在区间内返回 true；NaN / Inf 一律返回 false。
 * @note `QJsonValue::toDouble()` 对 `null`、字符串都返回 0，光判类型不够，
 *       必须再用本函数挡住「0,0 之外但我们其实没拿到」的脏数据。
 */
inline bool isValidCoordinate(qreal latitude, qreal longitude)
{
    return qIsFinite(latitude) && qIsFinite(longitude) && latitude >= kMinLatitudeDegrees &&
           latitude <= kMaxLatitudeDegrees && longitude >= kMinLongitudeDegrees &&
           longitude <= kMaxLongitudeDegrees;
}

/**
 * @brief 定位来源。
 *
 * @note 写入缓存是为了区分「24 小时内可以复用」与「必须重新定位」：手动地点来自设置，
 *       不进缓存；IP 与系统定位的结果才是缓存的主体。
 */
enum class LocationSource : qint32
{
    None = 0,    ///< 未知来源
    Manual = 1,  ///< 用户手填的城市名或经纬度
    Ip = 2,      ///< IP 定位（`widgets::HttpIpLocator`）
    System = 3   ///< Windows 定位（`win::SystemLocation`）
};

/**
 * @brief 取来源的落盘字符串。
 * @param source 定位来源。
 * @return `manual` / `ip` / `system`；未知来源返回空串。
 */
inline QString locationSourceName(LocationSource source)
{
    switch (source)
    {
        case LocationSource::None:
            return QString();
        case LocationSource::Manual:
            return QStringLiteral("manual");
        case LocationSource::Ip:
            return QStringLiteral("ip");
        case LocationSource::System:
            return QStringLiteral("system");
    }
    return QString();
}

/**
 * @brief 解析来源字符串。
 * @param text 落盘原文。
 * @param source 解析成功时写入来源。
 * @return 认识该字符串返回 true；否则返回 false 并保持 `source` 不变。
 */
inline bool parseLocationSource(QStringView text, LocationSource* source)
{
    const LocationSource candidates[] = {LocationSource::Manual, LocationSource::Ip,
                                         LocationSource::System};
    for (const LocationSource candidate : candidates)
    {
        if (locationSourceName(candidate) == text)
        {
            if (source != nullptr)
            {
                *source = candidate;
            }
            return true;
        }
    }
    return false;
}

/**
 * @brief 系统定位的许可记忆（契约 §8 第 3 条）。
 *
 * @note `Unknown` 表示从未申请过，也可以表示缓存里没有这个键：两者对调用方的含义相同
 *       （下次需要定位时正常申请）。
 */
enum class LocationConsent : qint32
{
    Unknown = 0,  ///< 未申请过，或缓存里没有记录
    Allowed = 1,  ///< 已获授权（落盘为 `granted`）
    Denied = 2    ///< 用户拒绝或系统关闭：之后不再弹窗（落盘为 `denied`）
};

/**
 * @brief 一条定位缓存。
 */
struct CachedLocation
{
    bool valid{false};                            ///< 是否有效
    qreal latitude{0.0};                          ///< 纬度（度）
    qreal longitude{0.0};                         ///< 经度（度）
    QString place;                                ///< 地名（可能为空）
    LocationSource source{LocationSource::None};  ///< 来源
    qint64 fetchedAtSecs{0};                      ///< 抓取时刻（UTC 秒）

    /**
     * @brief 判断缓存是否还在有效期内。
     * @param nowSecs 当前时刻（UTC 秒）。
     * @param maxAgeSecs 有效期（秒）；契约 §8 用 24 小时。
     * @return 有效、时间戳合理且 `now - fetchedAt` 落于 `[0, maxAgeSecs]` 时返回 true。
     * @note 系统时间被往回调时 `now - fetchedAt < 0`，此时按「不新鲜」处理：宁可多定位一次，
     *       也不要把一条未来时间戳当成永远有效。
     */
    bool isFresh(qint64 nowSecs, qint64 maxAgeSecs) const
    {
        if (!valid || fetchedAtSecs <= 0 || maxAgeSecs <= 0)
        {
            return false;
        }
        const qint64 ageSecs = nowSecs - fetchedAtSecs;
        return ageSecs >= 0 && ageSecs <= maxAgeSecs;
    }
};

/**
 * @brief `location-cache.json` 的读写（宿主进程内唯一入口）。
 *
 * @details
 * 每次 `saveXxx()` 都重新读盘、只改自己负责的键再原子写回，因此 `HttpIpLocator`、
 * `WeatherClient` 与 `SystemLocation` 可以各自保存而不丢别人的字段。
 *
 * @note 全部函数都做 IO，但只在「拿到一次定位」「申请完权限」「定时刷新到点」时调用，
 *       不在绘制路径上。任何失败都只记 warning 并返回 false，不抛异常。
 */
class LocationCache
{
public:
    /**
     * @brief 用显式文件路径构造。
     * @param filePath `location-cache.json` 的绝对路径；父目录不必预先存在。
     * @note 构造不做 IO：第一次 `load...()` / `save...()` 才碰磁盘。
     */
    explicit LocationCache(QString filePath);

    /**
     * @brief `location-cache.json` 的默认路径：`AppConfigLocation` 下，与 `widgets.json` 同目录。
     * @return 绝对路径；没有可写配置目录时返回空串。
     */
    static QString defaultFilePath();

    /// @brief 缓存文件路径（绝对路径）。
    QString filePath() const;

    /**
     * @brief 读取缓存里的定位结果。
     * @param location 读取成功时写入；读取失败或没有该项时 `valid` 为 false。
     * @return 读到了结构合法的 `location` 项返回 true。
     * @note 只有结构合法（坐标在区间内）才算命中；缺字段或坐标越界一律当作没有缓存。
     */
    bool loadLocation(CachedLocation* location) const;

    /**
     * @brief 读取系统定位许可。
     * @param consent 写入许可；没有记录时为 `Unknown`。
     * @return 缓存里有可识别的 `locationConsent` 记录返回 true；没有记录或值不认识返回 false。
     */
    bool loadConsent(LocationConsent* consent) const;

    /**
     * @brief 写入（或清除）定位结果。
     * @param location 待写入的定位；`valid == false` 时删除 `location` 键。
     * @return 落盘成功返回 true。
     * @note 坐标非法时按「清除」处理，不会把脏坐标写进文件。
     */
    bool saveLocation(const CachedLocation& location) const;

    /**
     * @brief 写入（或清除）系统定位许可。
     * @param consent 待写入的许可；`Unknown` 时删除 `locationConsent` 键。
     * @return 落盘成功返回 true。
     */
    bool saveConsent(LocationConsent consent) const;

private:
    /**
     * @brief 读整个 JSON 对象。
     * @return 文件不存在、超限、打不开或 JSON 损坏时返回空对象。
     */
    QJsonObject readObject() const;

    /**
     * @brief 原子写整个 JSON 对象。
     * @param object 待写入对象。
     * @return 目录创建、打开或提交失败时返回 false。
     */
    bool writeObject(const QJsonObject& object) const;

    /// 缓存文件绝对路径。
    QString m_filePath;
};
}  // namespace my_dock::win
