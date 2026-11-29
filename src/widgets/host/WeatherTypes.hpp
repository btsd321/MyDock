/**
 * @file   WeatherTypes.hpp
 * @brief  天气数据契约：快照、单日预报与未知天气快照（不含网络、不含缓存）。
 *
 * @details
 * 这三个类型同时被「客户端」(`WeatherClient`) 与「响应解析」(`WeatherPayload`) 使用。
 * 单独抽一个轻量头，是为了让纯解析单元不必包含 `WeatherClient.hpp`——否则解析 TU 会被
 * 连带拖进 `QNetworkAccessManager` 与 `LocationCache`（`QSaveFile`/`QStandardPaths`），
 * 既拖慢编译也把依赖方向搞反。
 *
 * 包含链：`WeatherConditions.hpp`（纯映射与文案）← 本文件 ← `WeatherClient.hpp` /
 * `WeatherPayload.hpp`。E3 仍然只 `#include "widgets/host/WeatherClient.hpp"` 即可拿到全部类型。
 *
 * @note
 * - `iconName` 只是图标名（`sun`、`cloud-rain`…），由绘制层拼成 `:/icons/ui/<name>.svg`。
 * - `valid == false` 表示「无有效数据」，此时 `iconName` 一定是 `cloud-question`。
 */

#pragma once

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QList>
#include <QMetaType>
#include <QString>
#include <QtGlobal>

#include "widgets/host/WeatherConditions.hpp"

namespace my_dock::widgets
{
/// 预报里保留的天数，契约 §8：当前天气 + 3 天预报。
inline constexpr qint32 kWeatherForecastDays = 3;

/**
 * @brief 3 天预报中的一天。
 */
struct DailyForecast
{
    QDate date;                  ///< 日期（来自 `daily.time`）
    QString iconName;            ///< 图标名，见 weatherIconName()
    QString condition;           ///< 中文描述
    qreal temperatureMaxC{0.0};  ///< 最高气温（摄氏度）
    qreal temperatureMinC{0.0};  ///< 最低气温（摄氏度）
};

/**
 * @brief 一次天气快照。
 */
struct WeatherSnapshot
{
    bool valid{false};                           ///< 是否有有效数据
    QString iconName{weatherUnknownIconName()};  ///< 当前天气图标名
    QString condition;                           ///< 当前天气中文描述
    qreal temperatureC{0.0};                     ///< 当前气温（摄氏度）
    qreal humidity{0.0};                         ///< 相对湿度（百分比）
    qreal windKmh{0.0};                          ///< 风速（km/h）
    QList<DailyForecast> daily;                  ///< 3 天预报，最多 kWeatherForecastDays 项
    QString place;                               ///< 展示用地名
    QDateTime observedAt;                        ///< 取到数据的时间（UTC）
};

/**
 * @brief 未知天气快照（失败、断网、定位失败时使用）。
 * @return `valid == false`、`iconName` 为 `cloud-question`、描述为「未知」的快照。
 */
inline WeatherSnapshot unknownWeatherSnapshot()
{
    WeatherSnapshot snapshot;
    snapshot.valid = false;
    snapshot.iconName = weatherUnknownIconName();
    snapshot.condition = QCoreApplication::translate("my_dock::widgets::WeatherClient", "未知");
    return snapshot;
}
}  // namespace my_dock::widgets

/// 让 `QVariant` 与队列连接认识天气快照。
Q_DECLARE_METATYPE(my_dock::widgets::WeatherSnapshot)
