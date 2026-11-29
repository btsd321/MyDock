/**
 * @file   WeatherConditions.cpp
 * @brief  WMO 代码映射、中文文案与手动坐标解析的实现。
 *
 * @details
 * 映射表照抄契约 §8 的最后一段（原文：`sun`、`moon-stars`（夜间晴）、`cloud`、`cloud-rain`、
 * `cloud-snow`、`cloud-storm`、`haze`，未覆盖一律 `cloud-question`）。代码值与含义的注释来自
 * Open-Meteo 文档的 WMO Weather interpretation codes 表，改表时请连注释一起改。
 *
 * @note 全是纯函数，没有日志、没有状态；错误路径都用返回值表达。
 */

#include <QChar>
#include <QCoreApplication>
#include <QStringList>
#include <QtGlobal>

#include <QLatin1Char>

#include "widgets/host/WeatherConditions.hpp"

namespace my_dock::widgets
{
namespace
{
/// 翻译上下文：与 `WeatherClient` 类名一致，`.ts` 里好找。
const char* translateContext()
{
    return "my_dock::widgets::WeatherClient";
}
}  // namespace

QString weatherUnknownIconName()
{
    return QStringLiteral("cloud-question");
}

QString weatherIconName(qint32 weatherCode, bool isDay)
{
    switch (weatherCode)
    {
        case 0:  // 晴
        case 1:  // 少云
            return isDay ? QStringLiteral("sun") : QStringLiteral("moon-stars");
        case 2:  // 多云
        case 3:  // 阴
            return QStringLiteral("cloud");
        case 45:  // 雾
        case 48:  // 雾凇
            return QStringLiteral("haze");
        case 51:  // 毛毛雨（弱）
        case 53:  // 毛毛雨（中）
        case 55:  // 毛毛雨（强）
        case 56:  // 冻毛毛雨（弱）
        case 57:  // 冻毛毛雨（强）
        case 61:  // 小雨
        case 63:  // 中雨
        case 65:  // 大雨
        case 66:  // 冻雨（弱）
        case 67:  // 冻雨（强）
        case 80:  // 小阵雨
        case 81:  // 阵雨
        case 82:  // 强阵雨
            return QStringLiteral("cloud-rain");
        case 71:  // 小雪
        case 73:  // 中雪
        case 75:  // 大雪
        case 77:  // 米雪
        case 85:  // 小阵雪
        case 86:  // 阵雪
            return QStringLiteral("cloud-snow");
        case 95:  // 雷阵雨
        case 96:  // 雷阵雨伴小冰雹
        case 99:  // 雷阵雨伴大冰雹
            return QStringLiteral("cloud-storm");
        default:
            return weatherUnknownIconName();
    }
}

QString weatherConditionText(qint32 weatherCode)
{
    switch (weatherCode)
    {
        case 0:
            return QCoreApplication::translate(translateContext(), "晴");
        case 1:
            return QCoreApplication::translate(translateContext(), "少云");
        case 2:
            return QCoreApplication::translate(translateContext(), "多云");
        case 3:
            return QCoreApplication::translate(translateContext(), "阴");
        case 45:
        case 48:
            return QCoreApplication::translate(translateContext(), "雾");
        case 51:
        case 53:
        case 55:
            return QCoreApplication::translate(translateContext(), "毛毛雨");
        case 56:
        case 57:
            return QCoreApplication::translate(translateContext(), "冻毛毛雨");
        case 61:
            return QCoreApplication::translate(translateContext(), "小雨");
        case 63:
            return QCoreApplication::translate(translateContext(), "中雨");
        case 65:
            return QCoreApplication::translate(translateContext(), "大雨");
        case 66:
        case 67:
            return QCoreApplication::translate(translateContext(), "冻雨");
        case 71:
            return QCoreApplication::translate(translateContext(), "小雪");
        case 73:
            return QCoreApplication::translate(translateContext(), "中雪");
        case 75:
            return QCoreApplication::translate(translateContext(), "大雪");
        case 77:
            return QCoreApplication::translate(translateContext(), "米雪");
        case 80:
            return QCoreApplication::translate(translateContext(), "小阵雨");
        case 81:
            return QCoreApplication::translate(translateContext(), "阵雨");
        case 82:
            return QCoreApplication::translate(translateContext(), "强阵雨");
        case 85:
            return QCoreApplication::translate(translateContext(), "小阵雪");
        case 86:
            return QCoreApplication::translate(translateContext(), "阵雪");
        case 95:
            return QCoreApplication::translate(translateContext(), "雷阵雨");
        case 96:
        case 99:
            return QCoreApplication::translate(translateContext(), "雷阵雨伴冰雹");
        default:
            return QCoreApplication::translate(translateContext(), "未知");
    }
}

QString weatherErrorMessage(WeatherError error)
{
    switch (error)
    {
        case WeatherError::None:
            return QString();
        case WeatherError::Disabled:
            return QCoreApplication::translate(translateContext(), "天气模块当前不可用");
        case WeatherError::NoLocation:
            return QCoreApplication::translate(translateContext(), "还没有确定地点，无法查询天气");
        case WeatherError::GeocodeMiss:
            return QCoreApplication::translate(translateContext(), "找不到这个地点");
        case WeatherError::Network:
            return QCoreApplication::translate(translateContext(), "网络连接失败，无法获取天气");
        case WeatherError::Timeout:
            return QCoreApplication::translate(translateContext(), "获取天气超时");
        case WeatherError::HttpStatus:
            return QCoreApplication::translate(translateContext(), "天气服务返回了错误状态码");
        case WeatherError::MalformedResponse:
            return QCoreApplication::translate(translateContext(), "天气数据无法解析");
    }
    return QString();
}

bool parseCoordinatePair(QStringView text, qreal* latitude, qreal* longitude)
{
    QString trimmed = text.toString().trimmed();
    if (trimmed.isEmpty())
    {
        return false;
    }
    // 全角逗号（U+FF0C）也算分隔符：用户从中文文档里复制坐标时很常见。
    // 每段各自的空白由下面的 trimmed() 处理，这里只管分隔符。
    trimmed.replace(QChar(0xFF0C), QLatin1Char(','));
    const QStringList parts = trimmed.split(QLatin1Char(','));
    if (parts.size() != 2)
    {
        return false;
    }
    bool latitudeOk = false;
    bool longitudeOk = false;
    const qreal parsedLatitude = parts.at(0).trimmed().toDouble(&latitudeOk);
    const qreal parsedLongitude = parts.at(1).trimmed().toDouble(&longitudeOk);
    if (!latitudeOk || !longitudeOk || !isValidWeatherCoordinate(parsedLatitude, parsedLongitude))
    {
        return false;
    }
    if (latitude != nullptr)
    {
        *latitude = parsedLatitude;
    }
    if (longitude != nullptr)
    {
        *longitude = parsedLongitude;
    }
    return true;
}
}  // namespace my_dock::widgets
