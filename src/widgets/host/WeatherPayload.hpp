/**
 * @file   WeatherPayload.hpp
 * @brief  Open-Meteo 响应解析：预报（当前天气 + 3 天）与地理编码（城市名 → 经纬度）。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 明确要求「天气 JSON 解析」放在 `src/widgets/`、不依赖 Win32、
 * 可直接单测；这里是它的实现入口。两个函数都是纯解析：
 * - `parseForecastPayload()`：`/v1/forecast` 的响应 → `WeatherSnapshot`；
 * - `parseGeocodePayload()`：`/v1/search` 的响应 → 经纬度与地名。
 *
 * 拆成独立文件的理由：解析规则改起来最频繁（字段改名、加 `is_day` 之类），而 `WeatherClient`
 * 本身已经有状态机、定时器与退避三层逻辑，混在一起既超 600 行也不好测。
 *
 * @note
 * - 全部函数不碰网络与文件，失败用返回值表达，不抛异常。
 * - 「缺字段」「类型不符」「越界」一律按失败返回，由调用方统一报
 *   `WeatherError::MalformedResponse`；不要在这里补默认值假装成功。
 * - 解析器不认识 `is_day`、`weather_code` 之外的字段，多余字段一律忽略（Open-Meteo 会加字段）。
 */

#pragma once

#include <QJsonObject>
#include <QString>
#include <QtGlobal>

#include "widgets/host/WeatherTypes.hpp"

namespace my_dock::widgets
{
/**
 * @brief 解析地理编码响应。
 * @param root 响应 JSON 对象。
 * @param latitude 成功时写入纬度。
 * @param longitude 成功时写入经度。
 * @param place 成功时写入展示地名：城市优先，其次省 / 州，最后国家。
 * @return 命中一条结果且经纬度合法返回 true。
 * @note `results` 为空数组表示「没有这个地名」，是正常的业务失败，不是解析错误。
 */
bool parseGeocodePayload(const QJsonObject& root, qreal* latitude, qreal* longitude,
                         QString* place);

/**
 * @brief 解析预报响应。
 * @param root 响应 JSON 对象。
 * @param place 展示用地名（响应里没有地名，只能由调用方提供）。
 * @param snapshot 成功时写入快照。
 * @return `current` 的天气代码与气温齐全、且至少解析出一天预报时返回 true。
 * @note 预报行没有 `is_day`，统一按白天图标表示；日期解析不了的条目会被跳过而不是整体失败，
 *       但如果一天都不剩则视为失败（契约要求界面有 3 天预报）。
 */
bool parseForecastPayload(const QJsonObject& root, const QString& place, WeatherSnapshot* snapshot);
}  // namespace my_dock::widgets
