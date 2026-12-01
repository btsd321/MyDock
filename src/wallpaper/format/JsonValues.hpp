/**
 * @file   JsonValues.hpp
 * @brief  解析层内部的 JSON 取值工具：文档读取、用户属性解包、宽松的数值 / 向量 / 颜色转换。
 *
 * @details
 * Wallpaper Engine 的 JSON 写法不统一：向量可能是空格分隔字符串（`"0.5 0.5 0.5"`）、
 * 数组（`[0.5, 0.5, 0.5]`）或对象（`{"x": 0.5, ...}`）；数值可能写成字符串；
 * 任何字段都可能被包成用户属性对象（`{"user": "...", "value": ...}`）。
 * 这里把这些写法统一转换，转换失败一律返回调用方给的默认值，不让单个字段拖垮整份文档。
 *
 * @note 仅供 `wallpaper/format` 目录内部使用，不属于对外契约。
 */
#pragma once

#include <QByteArray>
#include <QColor>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <optional>

#include <QVector2D>
#include <QVector3D>

namespace my_dock::wallpaper::format::detail
{
/**
 * @brief 解析一份 JSON 文档并要求根是对象。
 * @param json 文件字节（允许带 UTF-8 BOM）。
 * @param what 文档名称，用于错误文案（如「scene.json」）。
 * @param error 失败原因，可为 nullptr。
 * @return 根对象；超过 `kMaxJsonDocumentBytes`、语法错误或根不是对象时返回 `nullopt`。
 */
std::optional<QJsonObject> parseJsonObject(const QByteArray& json, const QString& what,
                                           QString* error);

/**
 * @brief 解开用户属性包装：`{"user": ..., "value": X}` 返回 X，其余原样返回。
 * @param value 原始值。
 * @return 解包后的值；嵌套包装最多解开 4 层。
 */
QJsonValue unwrapUserValue(const QJsonValue& value);

/**
 * @brief 把值读成有限实数。
 * @param value 数字、数字字符串、布尔或它们的用户属性包装。
 * @return 实数；无法转换或不是有限值时返回 `nullopt`。
 */
std::optional<qreal> readNumber(const QJsonValue& value);

/**
 * @brief 读实数，失败取默认值。
 * @param value 原始值。
 * @param fallback 默认值。
 * @return 转换结果或默认值。
 */
qreal toReal(const QJsonValue& value, qreal fallback);

/**
 * @brief 读 32 位整数（四舍五入）。
 * @param value 数字、数字字符串、布尔或它们的用户属性包装。
 * @return 整数；无法转换、不是有限值或超出 qint32 范围时返回 `nullopt`。
 */
std::optional<qint32> readInt32(const QJsonValue& value);

/**
 * @brief 读 32 位整数（四舍五入），失败或越界取默认值。
 * @param value 原始值。
 * @param fallback 默认值。
 * @return 转换结果或默认值。
 */
qint32 toInt32(const QJsonValue& value, qint32 fallback);

/**
 * @brief 读布尔：接受 bool、数字（非零为真）与 `"true"` / `"false"` / `"1"` / `"0"`。
 * @param value 原始值。
 * @param fallback 默认值。
 * @return 转换结果或默认值。
 */
bool toBool(const QJsonValue& value, bool fallback);

/**
 * @brief 读字符串，非字符串取默认值。
 * @param value 原始值。
 * @param fallback 默认值。
 * @return 字符串或默认值。
 */
QString toText(const QJsonValue& value, const QString& fallback = QString());

/**
 * @brief 把向量写法拆成分量。
 * @param value 空格分隔字符串、数字数组、`x/y/z/w` 对象、单个数字或它们的用户属性包装。
 * @return 分量列表；任一分量无法转换时返回空列表。
 */
QList<qreal> toComponents(const QJsonValue& value);

/**
 * @brief 读三维向量。
 * @param value 原始值；只有一个分量时广播到三个分量，分量不足时缺的取默认值。
 * @param fallback 默认值。
 * @return 向量或默认值。
 */
QVector3D toVector3(const QJsonValue& value, const QVector3D& fallback);

/**
 * @brief 读二维向量。
 * @param value 原始值；规则同 `toVector3()`。
 * @param fallback 默认值。
 * @return 向量或默认值。
 */
QVector2D toVector2(const QJsonValue& value, const QVector2D& fallback);

/**
 * @brief 读 0..1 浮点颜色（`"r g b"` 或 `"r g b a"`），分量钳制到 [0, 1]。
 * @param value 原始值。
 * @param fallback 默认值。
 * @return 颜色或默认值；少于 3 个分量时取默认值。
 */
QColor toColor(const QJsonValue& value, const QColor& fallback);

/**
 * @brief 拷贝对象并去掉已建模的键。
 * @param object 原对象。
 * @param modeledKeys 已建模的键。
 * @return 去掉这些键后的对象，由调用方自行保存为 `extra`。
 */
QJsonObject withoutKeys(const QJsonObject& object, const QStringList& modeledKeys);
}  // namespace my_dock::wallpaper::format::detail
