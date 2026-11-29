/**
 * @file   LaunchPadItemJson.hpp
 * @brief  用户条目的 JSON 编解码：LaunchPadItem 与单个 JSON 对象之间的互转。
 *
 * @details
 * 只做「字段级」转换，不做归一化：
 * - 字段缺失或类型不符时回退到 LaunchPadItem 的默认值（例如 `iconIndex` 回退 -1），
 *   并记一条 debug 日志，绝不因为一个字段写坏就丢掉整份配置。
 * - 空 target 的对象无法构成条目，`fromJson()` 返回 std::nullopt 并写入错误描述，
 *   由调用方（LaunchPadItemsStore）决定记日志与丢弃。
 * - id 补全、名称兜底、target 可达性校验、order 重排、条数上限等规则属于
 *   存储层与内存模型，不在这里做，避免同一条规则出现两份实现。
 */
#pragma once

#include <QJsonObject>
#include <QLoggingCategory>
#include <QString>
#include <optional>

#include "launcher/LaunchPadItem.hpp"

/// 条目 JSON 编解码的日志分类（字符串见 LaunchPadItemJson.cpp），供调用方按分类过滤。
Q_DECLARE_LOGGING_CATEGORY(lcLaunchPadItemJson)

namespace my_dock::launcher
{
/**
 * @brief 把条目序列化为 JSON 对象。
 * @param item 待序列化条目。
 * @return 含 id / name / target / iconPath / iconIndex / order 六个字段的对象。
 */
QJsonObject toJson(const LaunchPadItem& item);

/**
 * @brief 从 JSON 对象还原条目。
 * @param object 条目对象。
 * @param error 可选输出参数，失败时写入可读的中文错误描述；成功时清空。
 * @return 还原出的条目；target 为空（无任何可启动目标）时返回 std::nullopt。
 * @note 字段类型不符按「缺失」处理并回退默认值，只有「整个对象不可用」才失败。
 */
std::optional<LaunchPadItem> fromJson(const QJsonObject& object, QString* error = nullptr);
}  // namespace my_dock::launcher
