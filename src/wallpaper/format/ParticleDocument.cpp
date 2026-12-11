/**
 * @file   ParticleDocument.cpp
 * @brief  粒子 preset 与 `.tex-json` 雪碧图帧数的解析实现（口径见头文件）。
 *
 * @details
 * - `emitter[]`：`name` / `id` / `origin` / `directions` / `rate` / `distancemin` / `distancemax`；
 * - `initializer[]` / `operator[]`：只取 `name` 与 `id`，其余字段原样留在 `values`；
 * - `renderer[]`：取每项的 `name`，缺省按 `sprite` 处理（WE 的默认渲染器）；
 * - 顶层其余字段（`flags` / `children` / `controlpoint` 等）留在 `extra`。
 */

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QtGlobal>

#include "wallpaper/format/FormatError.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/JsonValues.hpp"
#include "wallpaper/format/ParticleDocument.hpp"

namespace my_dock::wallpaper::format
{
namespace
{
using detail::setFormatError;
using detail::toInt32;
using detail::toReal;
using detail::toText;
using detail::toVector3;
using detail::unwrapUserValue;
using detail::withoutKeys;

/**
 * @brief `emitter` / `initializer` / `operator` / `renderer` 里已建模的键。
 * @return 键列表。
 */
const QStringList& itemModeledKeys()
{
    static const QStringList keys{QStringLiteral("name"), QStringLiteral("id")};
    return keys;
}

/**
 * @brief `emitter` 里已建模的键。
 * @return 键列表。
 */
const QStringList& emitterModeledKeys()
{
    static const QStringList keys{QStringLiteral("name"),       QStringLiteral("id"),
                                  QStringLiteral("origin"),     QStringLiteral("directions"),
                                  QStringLiteral("rate"),       QStringLiteral("distancemin"),
                                  QStringLiteral("distancemax")};
    return keys;
}

/**
 * @brief 解析发射器列表。
 * @param value `emitter` 字段。
 * @param error 失败原因；可为 nullptr。
 * @return 发射器；条目数超限返回 `std::nullopt`。
 */
std::optional<QList<ParticleEmitter>> parseEmitters(const QJsonValue& value, QString* error)
{
    QList<ParticleEmitter> emitters;
    const QJsonArray array = unwrapUserValue(value).toArray();
    if (array.size() > kMaxParticleEmitters)
    {
        setFormatError(error, QStringLiteral("粒子发射器过多：%1").arg(array.size()));
        return std::nullopt;
    }
    for (const QJsonValue& element : array)
    {
        const QJsonObject object = element.toObject();
        if (object.isEmpty())
        {
            continue;
        }
        ParticleEmitter emitter;
        emitter.name = toText(object.value(QStringLiteral("name")));
        emitter.id = toInt32(object.value(QStringLiteral("id")), emitter.id);
        emitter.origin = toVector3(object.value(QStringLiteral("origin")), emitter.origin);
        emitter.directions =
            toVector3(object.value(QStringLiteral("directions")), emitter.directions);
        // 不可信的 rate 钳到上限：模拟层按 rate 逐颗生成，超大值会让加载线程空转
        emitter.rate = qBound(0.0, toReal(object.value(QStringLiteral("rate")), emitter.rate),
                              kMaxParticleRate);
        emitter.distanceMin =
            toReal(object.value(QStringLiteral("distancemin")), emitter.distanceMin);
        emitter.distanceMax =
            toReal(object.value(QStringLiteral("distancemax")), emitter.distanceMax);
        emitter.extra = withoutKeys(object, emitterModeledKeys());
        emitters.append(emitter);
    }
    return emitters;
}

/**
 * @brief 解析带名字与参数的条目列表（initializer / operator 共用）。
 * @param value 数组字段。
 * @param what 失败提示里的名字（`initializer` / `operator`）。
 * @param error 失败原因；可为 nullptr。
 * @return 条目；条目数超限返回 `std::nullopt`。
 */
template <typename Item>
std::optional<QList<Item>> parseItems(const QJsonValue& value, const QString& what, QString* error)
{
    QList<Item> items;
    const QJsonArray array = unwrapUserValue(value).toArray();
    if (array.size() > kMaxParticleItems)
    {
        setFormatError(error, QStringLiteral("粒子 %1 过多：%2").arg(what).arg(array.size()));
        return std::nullopt;
    }
    for (const QJsonValue& element : array)
    {
        const QJsonObject object = element.toObject();
        if (object.isEmpty())
        {
            continue;
        }
        Item item;
        item.name = toText(object.value(QStringLiteral("name")));
        item.id = toInt32(object.value(QStringLiteral("id")), item.id);
        item.values = withoutKeys(object, itemModeledKeys());
        item.extra = item.values;
        items.append(item);
    }
    return items;
}

/**
 * @brief 解析渲染器名列表。
 * @param value `renderer` 字段。
 * @param error 失败原因；可为 nullptr。
 * @return 渲染器名；没有任何名字时返回 `sprite`（WE 的默认渲染器）；条目数超限返回
 *         `std::nullopt`。
 */
std::optional<QStringList> parseRenderers(const QJsonValue& value, QString* error)
{
    QStringList renderers;
    const QJsonArray array = unwrapUserValue(value).toArray();
    if (array.size() > kMaxParticleItems)
    {
        setFormatError(error, QStringLiteral("粒子 renderer 过多：%1").arg(array.size()));
        return std::nullopt;
    }
    for (const QJsonValue& element : array)
    {
        const QString name = toText(element.toObject().value(QStringLiteral("name")));
        if (!name.isEmpty())
        {
            renderers.append(name);
        }
    }
    if (renderers.isEmpty())
    {
        renderers.append(QStringLiteral("sprite"));
    }
    return renderers;
}
}  // namespace

SpriteSheetInfo parseSpriteSheetInfo(const QByteArray& json)
{
    SpriteSheetInfo info;
    const std::optional<QJsonObject> root =
        detail::parseJsonObject(json, QStringLiteral("纹理 .tex-json"), nullptr);
    if (!root.has_value())
    {
        return info;
    }
    const QJsonArray sequences =
        unwrapUserValue(root->value(QStringLiteral("spritesheetsequences"))).toArray();
    if (sequences.isEmpty())
    {
        return info;
    }
    const QJsonObject sequence = sequences.at(0).toObject();
    info.frames = qBound(1, toInt32(sequence.value(QStringLiteral("frames")), 1), kMaxTexImages);
    const qreal sheetWidth = toReal(sequence.value(QStringLiteral("width")), 0.0);
    const qreal sheetHeight = toReal(sequence.value(QStringLiteral("height")), 0.0);
    if (info.frames > 1 && sheetWidth > 0.0 && sheetHeight > 0.0)
    {
        // 单行图集：单帧宽 = 整图宽 / 帧数
        const qreal frameWidth = sheetWidth / static_cast<qreal>(info.frames);
        const qreal ratio = frameWidth > 0.0 ? sheetHeight / frameWidth : 1.0;
        // 多行方图集按单行算会得到很大的比例（如 16），那种情况按正方形处理
        if (ratio > 0.0 && ratio <= 4.0)
        {
            info.frameRatio = ratio;
        }
    }
    return info;
}

qint32 parseSpriteSheetFrames(const QByteArray& json)
{
    return parseSpriteSheetInfo(json).frames;
}

std::optional<ParticlePreset> parseParticlePreset(const QByteArray& json, QString* error)
{
    const std::optional<QJsonObject> root =
        detail::parseJsonObject(json, QStringLiteral("粒子 preset"), error);
    if (!root.has_value())
    {
        return std::nullopt;
    }

    ParticlePreset preset;
    preset.material = toText(root->value(QStringLiteral("material")));
    if (preset.material.isEmpty())
    {
        setFormatError(error, QStringLiteral("粒子 preset 缺少 material"));
        return std::nullopt;
    }
    preset.maxCount = toInt32(root->value(QStringLiteral("maxcount")), 0);
    if (preset.maxCount < 1 || preset.maxCount > kMaxParticles)
    {
        setFormatError(error, QStringLiteral("粒子数上限非法：%1").arg(preset.maxCount));
        return std::nullopt;
    }
    preset.animationMode = toText(root->value(QStringLiteral("animationmode")));
    preset.startTime =
        qMax(0.0, toReal(root->value(QStringLiteral("starttime")), preset.startTime));
    preset.sequenceMultiplier =
        toReal(root->value(QStringLiteral("sequencemultiplier")), preset.sequenceMultiplier);

    const std::optional<QList<ParticleEmitter>> emitters =
        parseEmitters(root->value(QStringLiteral("emitter")), error);
    if (!emitters.has_value())
    {
        return std::nullopt;
    }
    preset.emitters = *emitters;

    const std::optional<QList<ParticleInitializer>> initializers = parseItems<ParticleInitializer>(
        root->value(QStringLiteral("initializer")), QStringLiteral("initializer"), error);
    if (!initializers.has_value())
    {
        return std::nullopt;
    }
    preset.initializers = *initializers;

    const std::optional<QList<ParticleOperator>> operators = parseItems<ParticleOperator>(
        root->value(QStringLiteral("operator")), QStringLiteral("operator"), error);
    if (!operators.has_value())
    {
        return std::nullopt;
    }
    preset.operators = *operators;

    const std::optional<QStringList> renderers =
        parseRenderers(root->value(QStringLiteral("renderer")), error);
    if (!renderers.has_value())
    {
        return std::nullopt;
    }
    preset.renderers = *renderers;

    preset.extra = detail::withoutKeys(
        *root,
        {QStringLiteral("material"), QStringLiteral("animationmode"), QStringLiteral("starttime"),
         QStringLiteral("sequencemultiplier"), QStringLiteral("maxcount"),
         QStringLiteral("emitter"), QStringLiteral("initializer"), QStringLiteral("operator"),
         QStringLiteral("renderer")});
    return preset;
}
}  // namespace my_dock::wallpaper::format
