/**
 * @file   MaterialDocument.cpp
 * @brief  模型 / 材质 / effect json 的解析实现。
 *
 * @details
 * -
 * 模型：`material`、`puppet`（骨骼动画模型路径）、`fullscreen`、`passthrough`、`width`、`height`；
 * - 材质：`passes[]`，每个 pass 取 shader、混合、剔除、深度、`textures`、`combos`、
 *   `constantshadervalues`；
 * - effect：`name`、`passes[]`（每个 pass 的 `material` 与 `target` / `bind` 等覆盖）、`fbos[]`。
 *
 * @note
 * - `textures` 的下标就是纹理槽号：`null` 与类型不对的元素都记为空串占位，不删除，
 *   否则后面的槽号整体错位；
 * - `combos` 与 `bind` 里类型不对的元素跳过；`combos` 的值转不成 qint32 也跳过；
 * - effect 的 `passMaterials` 与 `passOverrides` 等长、下标一一对应；没有 `material`
 *   的 pass（如 `command: copy`）记空串。
 */

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QtGlobal>

#include "wallpaper/format/FormatError.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/JsonValues.hpp"
#include "wallpaper/format/MaterialDocument.hpp"

namespace my_dock::wallpaper::format
{
namespace
{
using detail::setFormatError;
using detail::toBool;
using detail::toInt32;
using detail::toText;
using detail::unwrapUserValue;

/**
 * @brief 解析纹理槽列表。
 * @param value `textures` 字段。
 * @return 槽列表；非字符串元素记空串占位。
 */
QStringList parseTextures(const QJsonValue& value)
{
    QStringList textures;
    const QJsonArray array = unwrapUserValue(value).toArray();
    for (const QJsonValue& element : array)
    {
        textures.append(toText(element));
    }
    return textures;
}

/**
 * @brief 解析 combo 宏。
 * @param value `combos` 字段（对象）。
 * @return 宏名 → 整数值；值无法转成整数（含超出 qint32 范围）的跳过。
 */
QHash<QString, qint32> parseCombos(const QJsonValue& value)
{
    QHash<QString, qint32> combos;
    const QJsonObject object = unwrapUserValue(value).toObject();
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
    {
        const std::optional<qint32> number = detail::readInt32(it.value());
        if (number.has_value())
        {
            combos.insert(it.key(), *number);
        }
    }
    return combos;
}

/**
 * @brief 解析常量 uniform（保留原值，由使用方按 shader 声明的类型再转换）。
 * @param value `constantshadervalues` 字段（对象）。
 * @return uniform 名 → 原值。
 */
QHash<QString, QJsonValue> parseConstants(const QJsonValue& value)
{
    QHash<QString, QJsonValue> constants;
    const QJsonObject object = unwrapUserValue(value).toObject();
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
    {
        constants.insert(it.key(), it.value());
    }
    return constants;
}

/**
 * @brief 解析 effect pass 的纹理槽绑定。
 * @param value `bind` 字段（`[{"name": ..., "index": ...}]`）。
 * @return 槽号 → FBO 名；缺名、槽号为负或类型不对的元素跳过。
 */
QHash<qint32, QString> parseBinds(const QJsonValue& value)
{
    QHash<qint32, QString> binds;
    const QJsonArray array = unwrapUserValue(value).toArray();
    for (const QJsonValue& element : array)
    {
        const QJsonObject object = element.toObject();
        const QString name = toText(object.value(QStringLiteral("name")));
        const qint32 index = toInt32(object.value(QStringLiteral("index")), -1);
        if (!name.isEmpty() && index >= 0)
        {
            binds.insert(index, name);
        }
    }
    return binds;
}

/**
 * @brief 解析一个 pass（材质 pass 与 effect pass 共用）。
 * @param object pass JSON。
 * @return pass；缺失字段保持默认值。
 */
MaterialPass parsePass(const QJsonObject& object)
{
    MaterialPass pass;
    pass.shader = toText(object.value(QStringLiteral("shader")));
    pass.blending = toText(object.value(QStringLiteral("blending")), pass.blending);
    pass.cullMode = toText(object.value(QStringLiteral("cullmode")), pass.cullMode);
    pass.depthTest = toText(object.value(QStringLiteral("depthtest")), pass.depthTest);
    pass.depthWrite = toText(object.value(QStringLiteral("depthwrite")), pass.depthWrite);
    pass.textures = parseTextures(object.value(QStringLiteral("textures")));
    pass.combos = parseCombos(object.value(QStringLiteral("combos")));
    pass.constants = parseConstants(object.value(QStringLiteral("constantshadervalues")));
    pass.target = toText(object.value(QStringLiteral("target")));
    pass.binds = parseBinds(object.value(QStringLiteral("bind")));
    return pass;
}

/**
 * @brief 解析 effect 声明的 FBO 列表。
 * @param value `fbos` 字段。
 * @return FBO 列表；没有名字的元素跳过，缩小倍数小于 1 时按 1 处理。
 */
QList<EffectFbo> parseFbos(const QJsonValue& value)
{
    QList<EffectFbo> fbos;
    const QJsonArray array = unwrapUserValue(value).toArray();
    for (const QJsonValue& element : array)
    {
        const QJsonObject object = element.toObject();
        EffectFbo fbo;
        fbo.name = toText(object.value(QStringLiteral("name")));
        if (fbo.name.isEmpty())
        {
            continue;
        }
        fbo.scale = qMax(1, toInt32(object.value(QStringLiteral("scale")), fbo.scale));
        fbo.format = toText(object.value(QStringLiteral("format")), fbo.format);
        fbos.append(fbo);
    }
    return fbos;
}
}  // namespace

std::optional<ModelDocument> parseModelDocument(const QByteArray& json, QString* error)
{
    const std::optional<QJsonObject> root =
        detail::parseJsonObject(json, QStringLiteral("模型 json"), error);
    if (!root.has_value())
    {
        return std::nullopt;
    }
    ModelDocument model;
    model.material = toText(root->value(QStringLiteral("material")));
    model.fullscreen = toBool(root->value(QStringLiteral("fullscreen")), model.fullscreen);
    model.passthrough = toBool(root->value(QStringLiteral("passthrough")), model.passthrough);
    model.width = qMax(0, toInt32(root->value(QStringLiteral("width")), model.width));
    model.height = qMax(0, toInt32(root->value(QStringLiteral("height")), model.height));
    // puppet：模型绑定的骨骼动画文件（`models/*_puppet.mdl`），没有时是普通图片图层
    model.puppet = toText(root->value(QStringLiteral("puppet")));
    return model;
}

std::optional<MaterialDocument> parseMaterialDocument(const QByteArray& json, QString* error)
{
    const std::optional<QJsonObject> root =
        detail::parseJsonObject(json, QStringLiteral("材质 json"), error);
    if (!root.has_value())
    {
        return std::nullopt;
    }
    MaterialDocument material;
    const QJsonArray passes = root->value(QStringLiteral("passes")).toArray();
    for (const QJsonValue& element : passes)
    {
        if (element.isObject())
        {
            if (material.passes.size() >= kMaxMaterialPasses)
            {
                setFormatError(
                    error, QStringLiteral("材质 json 的 pass 超过 %1 个").arg(kMaxMaterialPasses));
                return std::nullopt;
            }
            material.passes.append(parsePass(element.toObject()));
        }
    }
    if (material.passes.isEmpty())
    {
        setFormatError(error, QStringLiteral("材质 json 没有任何 pass"));
        return std::nullopt;
    }
    return material;
}

std::optional<EffectDocument> parseEffectDocument(const QByteArray& json, QString* error)
{
    const std::optional<QJsonObject> root =
        detail::parseJsonObject(json, QStringLiteral("effect json"), error);
    if (!root.has_value())
    {
        return std::nullopt;
    }
    EffectDocument effect;
    effect.name = toText(root->value(QStringLiteral("name")));
    const QJsonArray passes = root->value(QStringLiteral("passes")).toArray();
    for (const QJsonValue& element : passes)
    {
        if (effect.passMaterials.size() >= kMaxParsedEffectPasses)
        {
            // 解析期就挡住：每个 pass 都要建若干容器，不能等 EffectChain 事后判定
            setFormatError(
                error,
                QStringLiteral("effect json 的 pass 超过 %1 个").arg(kMaxParsedEffectPasses));
            return std::nullopt;
        }
        if (!element.isObject())
        {
            // 非对象元素也占一个下标：场景 json 的 pass 覆盖按原数组下标对应，不能整体错位
            effect.passMaterials.append(QString());
            effect.passOverrides.append(MaterialPass());
            continue;
        }
        const QJsonObject object = element.toObject();
        effect.passMaterials.append(toText(object.value(QStringLiteral("material"))));
        effect.passOverrides.append(parsePass(object));
    }
    effect.fbos = parseFbos(root->value(QStringLiteral("fbos")));
    return effect;
}
}  // namespace my_dock::wallpaper::format
