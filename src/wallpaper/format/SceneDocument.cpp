/**
 * @file   SceneDocument.cpp
 * @brief  `scene.json` 解析实现：相机、全局参数与对象树。
 *
 * @details
 * - 对象类型按「哪个键存在」判定：`image` → 图层，`particle` → 粒子，`text` → 文字，
 *   `sound` → 音频，`light` → 光源，其余为 `Unknown`；
 * - 字段缺失或类型不对取默认值，不让单个坏对象拖垮整张壁纸；
 * - 对象的 `effects[].passes` 在文件里是数组，值模型是 QJsonObject：按 pass 下标的十进制字符串
 *   （`"0"`、`"1"`…）作键存放，下标与 effect json 的 pass 顺序一一对应；
 * - 已建模的键之外的字段原样留在 `extra`。
 *
 * @note 对象数超过 `kMaxSceneObjects` 判定整份文档失败（恶意或损坏），而不是截断。
 */

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "wallpaper/format/FormatError.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/JsonValues.hpp"
#include "wallpaper/format/SceneDocument.hpp"

namespace my_dock::wallpaper::format
{
namespace
{
using detail::setFormatError;
using detail::toBool;
using detail::toColor;
using detail::toInt32;
using detail::toReal;
using detail::toText;
using detail::toVector2;
using detail::toVector3;
using detail::unwrapUserValue;
using detail::withoutKeys;

/**
 * @brief `general` 里已建模的键。
 * @return 键列表。
 */
const QStringList& generalModeledKeys()
{
    static const QStringList keys{QStringLiteral("clearcolor"), QStringLiteral("clearenabled"),
                                  QStringLiteral("orthogonalprojection"), QStringLiteral("bloom")};
    return keys;
}

/**
 * @brief 对象上已建模的键。
 * @return 键列表。
 */
const QStringList& objectModeledKeys()
{
    static const QStringList keys{QStringLiteral("id"),
                                  QStringLiteral("name"),
                                  QStringLiteral("image"),
                                  QStringLiteral("origin"),
                                  QStringLiteral("angles"),
                                  QStringLiteral("scale"),
                                  QStringLiteral("size"),
                                  QStringLiteral("color"),
                                  QStringLiteral("alpha"),
                                  QStringLiteral("visible"),
                                  QStringLiteral("parent"),
                                  QStringLiteral("effects"),
                                  QStringLiteral("animationlayers"),
                                  QStringLiteral("instanceoverride"),
                                  QStringLiteral("particle")};
    return keys;
}

/**
 * @brief 解析对象的动画层（`animationlayers[]`）。
 * @param value `animationlayers` 字段。
 * @return 动画层；非对象元素跳过，字段缺失取默认值。
 */
QList<SceneAnimationLayer> parseAnimationLayers(const QJsonValue& value)
{
    QList<SceneAnimationLayer> layers;
    const QJsonArray array = unwrapUserValue(value).toArray();
    for (const QJsonValue& element : array)
    {
        const QJsonObject object = element.toObject();
        if (object.isEmpty())
        {
            continue;
        }
        SceneAnimationLayer layer;
        layer.animation = toInt32(object.value(QStringLiteral("animation")), layer.animation);
        layer.rate = toReal(object.value(QStringLiteral("rate")), layer.rate);
        layer.blend = qBound(0.0, toReal(object.value(QStringLiteral("blend")), layer.blend), 1.0);
        layer.additive = toBool(object.value(QStringLiteral("additive")), layer.additive);
        // visible 在文件里是布尔或 `{ "user": ..., "value": bool }` 两种形态
        layer.visible =
            toBool(unwrapUserValue(object.value(QStringLiteral("visible"))), layer.visible);
        layers.append(layer);
    }
    return layers;
}

/**
 * @brief 解析相机。
 * @param value `camera` 字段。
 * @return 相机；字段缺失取默认值。
 */
SceneCamera parseCamera(const QJsonValue& value)
{
    SceneCamera camera;
    const QJsonObject object = unwrapUserValue(value).toObject();
    camera.center = toVector3(object.value(QStringLiteral("center")), camera.center);
    camera.eye = toVector3(object.value(QStringLiteral("eye")), camera.eye);
    camera.up = toVector3(object.value(QStringLiteral("up")), camera.up);
    return camera;
}

/**
 * @brief 解析正交投影尺寸。
 * @param value `orthogonalprojection` 字段（对象或 null）。
 * @return 宽高都为正时返回尺寸，否则返回空尺寸（透视投影）。
 */
QSize parseOrthogonalSize(const QJsonValue& value)
{
    const QJsonObject object = unwrapUserValue(value).toObject();
    const qint32 width = toInt32(object.value(QStringLiteral("width")), 0);
    const qint32 height = toInt32(object.value(QStringLiteral("height")), 0);
    if (width <= 0 || height <= 0)
    {
        return QSize();
    }
    return QSize(width, height);
}

/**
 * @brief 解析全局参数。
 * @param value `general` 字段。
 * @return 全局参数；未建模的字段留在 `extra`。
 */
SceneGeneral parseGeneral(const QJsonValue& value)
{
    SceneGeneral general;
    const QJsonObject object = unwrapUserValue(value).toObject();
    general.clearColor = toColor(object.value(QStringLiteral("clearcolor")), general.clearColor);
    general.clearEnabled =
        toBool(object.value(QStringLiteral("clearenabled")), general.clearEnabled);
    general.orthogonalSize =
        parseOrthogonalSize(object.value(QStringLiteral("orthogonalprojection")));
    general.bloom = toBool(object.value(QStringLiteral("bloom")), general.bloom);
    general.extra = withoutKeys(object, generalModeledKeys());
    return general;
}

/**
 * @brief 按对象携带的键判定类型。
 * @param object 对象。
 * @return 类型。
 */
SceneObjectKind detectKind(const QJsonObject& object)
{
    if (object.contains(QStringLiteral("image")))
    {
        return SceneObjectKind::Image;
    }
    if (object.contains(QStringLiteral("particle")))
    {
        return SceneObjectKind::Particle;
    }
    if (object.contains(QStringLiteral("text")))
    {
        return SceneObjectKind::Text;
    }
    if (object.contains(QStringLiteral("sound")))
    {
        return SceneObjectKind::Sound;
    }
    if (object.contains(QStringLiteral("light")))
    {
        return SceneObjectKind::Light;
    }
    return SceneObjectKind::Unknown;
}

/**
 * @brief 把 effect 的 `passes` 数组按下标转成对象。
 * @param value `passes` 字段；是对象时原样返回。
 * @return 以 `"0"`、`"1"`… 为键的对象；非对象元素跳过（下标仍占位）。
 */
QJsonObject passesByIndex(const QJsonValue& value)
{
    if (value.isObject())
    {
        return value.toObject();
    }
    QJsonObject passes;
    const QJsonArray array = value.toArray();
    for (qsizetype index = 0; index < array.size(); ++index)
    {
        const QJsonValue pass = array.at(index);
        if (pass.isObject())
        {
            passes.insert(QString::number(index), pass);
        }
    }
    return passes;
}

/**
 * @brief 解析对象的效果链。
 * @param value `effects` 字段。
 * @return 效果列表；非对象元素与没有 `file` 的元素跳过。
 */
QList<SceneEffect> parseEffects(const QJsonValue& value)
{
    QList<SceneEffect> effects;
    const QJsonArray array = unwrapUserValue(value).toArray();
    for (const QJsonValue& element : array)
    {
        const QJsonObject object = element.toObject();
        SceneEffect effect;
        effect.file = toText(object.value(QStringLiteral("file")));
        if (effect.file.isEmpty())
        {
            continue;
        }
        effect.id = toInt32(object.value(QStringLiteral("id")), 0);
        effect.visible = toBool(object.value(QStringLiteral("visible")), true);
        effect.passes = passesByIndex(object.value(QStringLiteral("passes")));
        effect.passesList = object.value(QStringLiteral("passes")).toArray();
        // 同一份数组再按对象形式存一份：非对象元素也占一个下标，下标与 effect json 的 pass 序号一致
        effect.passList.reserve(effect.passesList.size());
        for (qsizetype index = 0; index < effect.passesList.size(); ++index)
        {
            effect.passList.append(effect.passesList.at(index).toObject());
        }
        effects.append(effect);
    }
    return effects;
}

/**
 * @brief 解析粒子实例覆盖（`instanceoverride`）。
 * @param value `instanceoverride` 字段。
 * @return 覆盖倍率；字段缺失或不是对象时全部取 1.0（等于不改）。倍率为负按 0 处理，
 *         `alpha` 另外封顶到 1.0。
 */
ParticleInstanceOverride parseParticleInstance(const QJsonValue& value)
{
    ParticleInstanceOverride result;
    const QJsonObject object = unwrapUserValue(value).toObject();
    if (object.isEmpty())
    {
        return result;
    }
    // 每个键既可能是裸数字，也可能是 `{ "user": ..., "value": 数字 }`
    const auto factor = [&object](const QString& key, qreal fallback)
    {
        const QJsonValue raw = unwrapUserValue(object.value(key));
        return qMax(0.0, toReal(raw, fallback));
    };
    result.alpha = qBound(0.0, factor(QStringLiteral("alpha"), result.alpha), 1.0);
    result.count = factor(QStringLiteral("count"), result.count);
    result.lifetime = factor(QStringLiteral("lifetime"), result.lifetime);
    result.rate = factor(QStringLiteral("rate"), result.rate);
    result.size = factor(QStringLiteral("size"), result.size);
    result.speed = factor(QStringLiteral("speed"), result.speed);
    return result;
}

/**
 * @brief 解析一个场景对象。
 * @param object 对象 JSON。
 * @return 场景对象；字段缺失取默认值。
 */
SceneObject parseObject(const QJsonObject& object)
{
    SceneObject result;
    result.id = toInt32(object.value(QStringLiteral("id")), 0);
    result.name = toText(object.value(QStringLiteral("name")));
    result.kind = detectKind(object);
    result.image = toText(object.value(QStringLiteral("image")));
    result.origin = toVector3(object.value(QStringLiteral("origin")), result.origin);
    result.angles = toVector3(object.value(QStringLiteral("angles")), result.angles);
    result.scale = toVector3(object.value(QStringLiteral("scale")), result.scale);
    result.size = toVector2(object.value(QStringLiteral("size")), result.size);
    result.color = toColor(object.value(QStringLiteral("color")), result.color);
    result.alpha = qBound(0.0, toReal(object.value(QStringLiteral("alpha")), result.alpha), 1.0);
    result.visible = toBool(object.value(QStringLiteral("visible")), result.visible);
    result.parent = toInt32(object.value(QStringLiteral("parent")), result.parent);
    result.particle = toText(unwrapUserValue(object.value(QStringLiteral("particle"))));
    result.particleInstance =
        parseParticleInstance(object.value(QStringLiteral("instanceoverride")));
    result.animationLayers = parseAnimationLayers(object.value(QStringLiteral("animationlayers")));
    result.effects = parseEffects(object.value(QStringLiteral("effects")));
    result.extra = withoutKeys(object, objectModeledKeys());
    return result;
}
}  // namespace

std::optional<SceneDocument> parseSceneDocument(const QByteArray& json, QString* error)
{
    const std::optional<QJsonObject> root =
        detail::parseJsonObject(json, QStringLiteral("scene.json"), error);
    if (!root.has_value())
    {
        return std::nullopt;
    }
    const QJsonArray objects = root->value(QStringLiteral("objects")).toArray();
    if (objects.size() > kMaxSceneObjects)
    {
        setFormatError(error, QStringLiteral("scene.json 对象过多：%1").arg(objects.size()));
        return std::nullopt;
    }

    SceneDocument document;
    document.camera = parseCamera(root->value(QStringLiteral("camera")));
    document.general = parseGeneral(root->value(QStringLiteral("general")));
    document.objects.reserve(objects.size());
    for (const QJsonValue& element : objects)
    {
        // 非对象元素没有任何可用信息，跳过而不是让整张壁纸失败
        if (element.isObject())
        {
            document.objects.append(parseObject(element.toObject()));
        }
    }
    return document;
}
}  // namespace my_dock::wallpaper::format
