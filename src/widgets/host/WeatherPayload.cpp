/**
 * @file   WeatherPayload.cpp
 * @brief  Open-Meteo 响应解析实现（纯 JSON 处理，无网络、无状态）。
 *
 * @details
 * 字段名与请求参数同名，集中在这里定义成函数，读写成对出现；解析只认契约 §8 列出的字段，
 * 其余一律忽略，因此 Open-Meteo 增加字段不会让解析失败。
 *
 * @note 日志不在这里打：解析失败由 `WeatherClient` 统一记 `mydock.widgets.weather`。
 */

#include <QDate>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QtGlobal>

#include "widgets/host/WeatherPayload.hpp"

namespace my_dock::widgets
{
namespace
{
/// @brief 响应里的 `current` 对象。
QString keyCurrent()
{
    return QStringLiteral("current");
}

/// @brief 响应里的 `daily` 对象。
QString keyDaily()
{
    return QStringLiteral("daily");
}

/// @brief 响应里的 `weather_code`。
QString keyWeatherCode()
{
    return QStringLiteral("weather_code");
}

/// @brief 响应里的 `temperature_2m`（当前气温）。
QString keyTemperature()
{
    return QStringLiteral("temperature_2m");
}

/// @brief 响应里的 `relative_humidity_2m`。
QString keyHumidity()
{
    return QStringLiteral("relative_humidity_2m");
}

/// @brief 响应里的 `wind_speed_10m`（单位 km/h）。
QString keyWind()
{
    return QStringLiteral("wind_speed_10m");
}

/// @brief 响应里的 `is_day`（1 白天 / 0 夜间）。
QString keyIsDay()
{
    return QStringLiteral("is_day");
}

/// @brief 响应里的 `time`（预报日期数组）。
QString keyTime()
{
    return QStringLiteral("time");
}

/// @brief 响应里的 `temperature_2m_max`。
QString keyTemperatureMax()
{
    return QStringLiteral("temperature_2m_max");
}

/// @brief 响应里的 `temperature_2m_min`。
QString keyTemperatureMin()
{
    return QStringLiteral("temperature_2m_min");
}

/// @brief 响应里的 `latitude`（地理编码结果）。
QString keyLatitude()
{
    return QStringLiteral("latitude");
}

/// @brief 响应里的 `longitude`（地理编码结果）。
QString keyLongitude()
{
    return QStringLiteral("longitude");
}

/// @brief 响应里的 `name`（地名）。
QString keyName()
{
    return QStringLiteral("name");
}

/// @brief 响应里的 `admin1`（省 / 州，地名兜底）。
QString keyAdmin1()
{
    return QStringLiteral("admin1");
}

/// @brief 响应里的 `country`（国家，地名兜底）。
QString keyCountry()
{
    return QStringLiteral("country");
}

/// @brief 响应里的 `results`（地理编码结果数组）。
QString keyResults()
{
    return QStringLiteral("results");
}
}  // namespace

bool parseGeocodePayload(const QJsonObject& root, qreal* latitude, qreal* longitude, QString* place)
{
    const QJsonArray results = root.value(keyResults()).toArray();
    if (results.isEmpty() || !results.at(0).isObject())
    {
        return false;
    }
    const QJsonObject first = results.at(0).toObject();
    const QJsonValue latitudeValue = first.value(keyLatitude());
    const QJsonValue longitudeValue = first.value(keyLongitude());
    if (!latitudeValue.isDouble() || !longitudeValue.isDouble())
    {
        return false;
    }
    const qreal parsedLatitude = latitudeValue.toDouble();
    const qreal parsedLongitude = longitudeValue.toDouble();
    if (!isValidWeatherCoordinate(parsedLatitude, parsedLongitude))
    {
        return false;
    }

    QString parsedPlace = first.value(keyName()).toString().trimmed();
    if (parsedPlace.isEmpty())
    {
        parsedPlace = first.value(keyAdmin1()).toString().trimmed();
    }
    if (parsedPlace.isEmpty())
    {
        parsedPlace = first.value(keyCountry()).toString().trimmed();
    }
    if (latitude != nullptr)
    {
        *latitude = parsedLatitude;
    }
    if (longitude != nullptr)
    {
        *longitude = parsedLongitude;
    }
    if (place != nullptr)
    {
        *place = parsedPlace;
    }
    return true;
}

bool parseForecastPayload(const QJsonObject& root, const QString& place, WeatherSnapshot* snapshot)
{
    if (snapshot == nullptr)
    {
        return false;
    }
    const QJsonObject current = root.value(keyCurrent()).toObject();
    const QJsonValue codeValue = current.value(keyWeatherCode());
    const QJsonValue temperatureValue = current.value(keyTemperature());
    if (!codeValue.isDouble() || !temperatureValue.isDouble())
    {
        return false;
    }

    WeatherSnapshot parsed;
    parsed.valid = true;
    const qint32 weatherCode = static_cast<qint32>(codeValue.toDouble());
    // `is_day` 缺字段时按白天处理：宁可显示太阳，也不要在白天显示月亮。
    const bool isDay = current.value(keyIsDay()).toInt(1) != 0;
    parsed.iconName = weatherIconName(weatherCode, isDay);
    parsed.condition = weatherConditionText(weatherCode);
    parsed.temperatureC = temperatureValue.toDouble();
    parsed.humidity = current.value(keyHumidity()).toDouble(0.0);
    parsed.windKmh = current.value(keyWind()).toDouble(0.0);
    parsed.place = place;
    parsed.observedAt = QDateTime::currentDateTimeUtc();

    const QJsonObject daily = root.value(keyDaily()).toObject();
    const QJsonArray times = daily.value(keyTime()).toArray();
    const QJsonArray codes = daily.value(keyWeatherCode()).toArray();
    const QJsonArray maximums = daily.value(keyTemperatureMax()).toArray();
    const QJsonArray minimums = daily.value(keyTemperatureMin()).toArray();
    const qsizetype available =
        qMin(times.size(), qMin(codes.size(), qMin(maximums.size(), minimums.size())));
    const qsizetype limit = qMin(available, static_cast<qsizetype>(kWeatherForecastDays));
    for (qsizetype index = 0; index < limit; ++index)
    {
        const QDate date = QDate::fromString(times.at(index).toString(), Qt::ISODate);
        if (!date.isValid())
        {
            continue;  // 日期解析不了就跳过这一天，不当成整体失败
        }
        const qint32 dailyCode = static_cast<qint32>(codes.at(index).toDouble(0.0));
        DailyForecast forecast;
        forecast.date = date;
        // 预报行没有 `is_day`，统一按白天图标表示。
        forecast.iconName = weatherIconName(dailyCode, true);
        forecast.condition = weatherConditionText(dailyCode);
        forecast.temperatureMaxC = maximums.at(index).toDouble(0.0);
        forecast.temperatureMinC = minimums.at(index).toDouble(0.0);
        parsed.daily.append(forecast);
    }
    if (parsed.daily.isEmpty())
    {
        return false;
    }
    *snapshot = parsed;
    return true;
}
}  // namespace my_dock::widgets
