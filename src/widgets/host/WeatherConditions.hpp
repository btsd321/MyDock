/**
 * @file   WeatherConditions.hpp
 * @brief  天气状况的纯逻辑：WMO 代码映射、中文文案、错误文案与手动坐标解析。
 *
 * @details
 * 契约 [docs/widget-host.md] §8 最后一段要求把 Open-Meteo 的 WMO `weather_code` 映射到 7 个
 * 已下载的图标（`sun` / `moon-stars` / `cloud` / `cloud-rain` / `cloud-snow` /
 * `cloud-storm` / `haze`），未覆盖的代码一律 `cloud-question`。
 *
 * 这些函数与网络、缓存、定时器完全无关，抽成独立文件的原因有两条：
 * - 单文件 600 行上限（[docs/cpp-typle.md] 第四章），客户端本身已经很长；
 * - 映射表与文案是**最容易改、也最该单测**的部分，放这里可以让 `WeatherClient` 只管流程。
 *
 * @note
 * - 全部是纯函数：不读配置、不碰 IO、不用成员状态，可以直接单测。
 * - 面向用户的文案走 `QCoreApplication::translate`（这里是自由函数，没有 `tr()` 上下文），
 *   翻译上下文固定 `my_dock::widgets::WeatherClient`，与配置文件里的类名一致。
 * - `WeatherError` 也放在这里：错误分类与它的文案是一对，`WeatherClient` 只是使用者。
 */

#pragma once

#include <QMetaType>
#include <QString>
#include <QStringView>
#include <QtGlobal>

namespace my_dock::widgets
{
/// 纬度合法区间下限（度）。
/// @note 与 `win::LocationCache` 的 `kMinLatitudeDegrees` 是同一个事实：坐标区间不随层变，
///       但 `widgets` 的纯逻辑 TU 不该为了两个常量去包含 `win/LocationCache.hpp`（那会连带
///       拉进 `QSaveFile` / `QStandardPaths`），因此这里保留一份，改区间时两处一起改。
inline constexpr qreal kMinWeatherLatitudeDegrees = -90.0;

/// 纬度合法区间上限（度）。
inline constexpr qreal kMaxWeatherLatitudeDegrees = 90.0;

/// 经度合法区间下限（度）。
inline constexpr qreal kMinWeatherLongitudeDegrees = -180.0;

/// 经度合法区间上限（度）。
inline constexpr qreal kMaxWeatherLongitudeDegrees = 180.0;

/**
 * @brief 判断坐标是否落在合法区间内。
 * @param latitude 纬度（度）。
 * @param longitude 经度（度）。
 * @return 两个值都是有限数且落在区间内返回 true；NaN / Inf 一律返回 false。
 * @note 判据与 `win::isValidCoordinate()` 一致（见上面的区间常量注释）。
 */
inline bool isValidWeatherCoordinate(qreal latitude, qreal longitude)
{
    return qIsFinite(latitude) && qIsFinite(longitude) && latitude >= kMinWeatherLatitudeDegrees &&
           latitude <= kMaxWeatherLatitudeDegrees && longitude >= kMinWeatherLongitudeDegrees &&
           longitude <= kMaxWeatherLongitudeDegrees;
}

/**
 * @brief 未知天气的图标名（不含 `:/icons/ui/` 前缀与 `.svg` 后缀）。
 * @return 固定返回 `cloud-question`。
 */
QString weatherUnknownIconName();

/**
 * @brief 天气请求的失败分类。
 *
 * @note 与 `IpLocateError` 分开：天气失败里还有「地点解析不到」和「还没有地点」两种定位类
 *       失败，混进 IP 定位的错误码会让调用方分不清该重试还是该弹窗。
 */
enum class WeatherError : qint32
{
    None = 0,              ///< 成功
    Disabled = 1,          ///< 模块停用或端点配置不完整
    NoLocation = 2,        ///< 还没有任何地点信息（应转去定位，不是网络问题）
    GeocodeMiss = 3,       ///< 手动地点解析不到
    Network = 4,           ///< 传输层错误
    Timeout = 5,           ///< 超过 `timeoutMs` 没有响应
    HttpStatus = 6,        ///< 非 2xx
    MalformedResponse = 7  ///< 响应不是 JSON 或缺少必需字段
};

/**
 * @brief 把 WMO 天气代码映射成图标名（契约 §8 的映射表）。
 * @param weatherCode Open-Meteo 的 `weather_code`（WMO 4677 子集）。
 * @param isDay 是否白天；只有晴（0、1）会因夜间改用 `moon-stars`。
 * @return `sun` / `moon-stars` / `cloud` / `cloud-rain` / `cloud-snow` / `cloud-storm` /
 *         `haze`；未覆盖的代码一律 `cloud-question`。
 */
QString weatherIconName(qint32 weatherCode, bool isDay);

/**
 * @brief 把 WMO 天气代码映射成中文描述。
 * @param weatherCode Open-Meteo 的 `weather_code`。
 * @return 面向用户的一句话；未覆盖的代码返回 `tr("未知")`。
 */
QString weatherConditionText(qint32 weatherCode);

/**
 * @brief 取天气失败分类的中文描述。
 * @param error 失败分类。
 * @return 面向用户的一句话；成功返回空串。
 */
QString weatherErrorMessage(WeatherError error);

/**
 * @brief 解析手动地点里的 `"纬度,经度"`（也接受全角逗号）。
 * @param text 手动地点原文，如 `"31.86,117.28"`。
 * @param latitude 解析成功时写入纬度。
 * @param longitude 解析成功时写入经度。
 * @return 恰好两段、都能转成数字且落在合法区间内返回 true。
 * @note 只要不是「两段数字」就返回 false，由调用方按城市名走地理编码；因此城市名里带逗号
 *       不会被误判成坐标。
 */
bool parseCoordinatePair(QStringView text, qreal* latitude, qreal* longitude);
}  // namespace my_dock::widgets

/// 让 `QVariant` 与队列连接认识天气失败分类。
Q_DECLARE_METATYPE(my_dock::widgets::WeatherError)
