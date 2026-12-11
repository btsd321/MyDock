/**
 * @file   SceneGraph.cpp
 * @brief  SceneGraph 实现：模型 → 材质 → 纹理的引用解析、parent 变换与可见性级联。
 */
#include <QHash>
#include <QLoggingCategory>
#include <QSet>
#include <QtMath>
#include <cmath>
#include <utility>

#include "wallpaper/format/MaterialDocument.hpp"
#include "wallpaper/format/ParticleDocument.hpp"
#include "wallpaper/scene/SceneGraph.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcSceneGraph, "mydock.wallpaper.scene")

/// parent 链允许的最大深度：超过视为环或恶意构造，按根对象处理。
constexpr qint32 kMaxParentDepth = 64;

/**
 * @brief 对象类型名（日志用）。
 * @param kind 对象类型。
 * @return 名称。
 */
QString kindName(format::SceneObjectKind kind)
{
    switch (kind)
    {
        case format::SceneObjectKind::Image:
            return QStringLiteral("图层");
        case format::SceneObjectKind::Particle:
            return QStringLiteral("粒子");
        case format::SceneObjectKind::Text:
            return QStringLiteral("文字");
        case format::SceneObjectKind::Sound:
            return QStringLiteral("音频");
        case format::SceneObjectKind::Light:
            return QStringLiteral("光源");
        case format::SceneObjectKind::Unknown:
        default:
            return QStringLiteral("未识别对象");
    }
}

/**
 * @brief 级联状态：世界变换与可见性。
 */
struct WorldState
{
    QMatrix4x4 transform;  ///< 世界变换
    bool visible{true};    ///< 级联后的可见性
};

/**
 * @brief 按 parent 链计算对象的世界状态（带备忘）。
 * @param index 对象下标。
 * @param document 文档。
 * @param byId id → 下标。
 * @param memo 已计算结果。
 * @param depth 当前递归深度。
 * @return 世界状态。
 */
WorldState worldState(qsizetype index, const format::SceneDocument& document,
                      const QHash<qint32, qsizetype>& byId, QHash<qsizetype, WorldState>* memo,
                      qint32 depth)
{
    const auto cached = memo->constFind(index);
    if (cached != memo->constEnd())
    {
        return *cached;
    }
    const format::SceneObject& object = document.objects.at(index);
    WorldState state;
    state.transform = localTransform(object);
    state.visible = object.visible;
    const auto parent = byId.constFind(object.parent);
    if (object.parent >= 0 && parent != byId.constEnd() && *parent != index &&
        depth < kMaxParentDepth)
    {
        const WorldState parentState = worldState(*parent, document, byId, memo, depth + 1);
        state.transform = parentState.transform * state.transform;
        state.visible = state.visible && parentState.visible;
    }
    memo->insert(index, state);
    return state;
}

/**
 * @brief 记录一个被跳过的对象。
 * @param graph 输出场景图。
 * @param object 对象。
 * @param reason 原因。
 */
void skip(SceneGraph* graph, const format::SceneObject& object, const QString& reason)
{
    const QString line = QStringLiteral("#%1 %2：%3").arg(object.id).arg(object.name, reason);
    qCInfo(lcSceneGraph).noquote() << "跳过场景对象" << line;
    graph->skipped.append(line);
}
}  // namespace

rhi::BlendMode blendModeFromMaterial(const QString& blending)
{
    const QString key = blending.trimmed().toLower();
    if (key == QStringLiteral("additive"))
    {
        return rhi::BlendMode::Additive;
    }
    if (key == QStringLiteral("normal") || key == QStringLiteral("disabled") ||
        key == QStringLiteral("opaque"))
    {
        return rhi::BlendMode::Opaque;
    }
    return rhi::BlendMode::Translucent;
}

QString texturePathForName(const QString& name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QStringLiteral("_rt_")))
    {
        return {};
    }
    if (trimmed.endsWith(QStringLiteral(".tex"), Qt::CaseInsensitive))
    {
        return trimmed;
    }
    return QStringLiteral("materials/") + trimmed + QStringLiteral(".tex");
}

QMatrix4x4 localTransform(const format::SceneObject& object)
{
    QMatrix4x4 matrix;
    matrix.translate(object.origin);
    // WE 的 angles 以弧度存放，按 z、y、x 依次旋转
    constexpr float kRadToDeg = 57.29577951308232F;
    matrix.rotate(object.angles.z() * kRadToDeg, 0.0F, 0.0F, 1.0F);
    matrix.rotate(object.angles.y() * kRadToDeg, 0.0F, 1.0F, 0.0F);
    matrix.rotate(object.angles.x() * kRadToDeg, 1.0F, 0.0F, 0.0F);
    matrix.scale(object.scale);
    return matrix;
}

SceneGraph buildSceneGraph(const format::SceneDocument& document, const AssetReader& reader)
{
    SceneGraph graph;
    graph.sceneSize = document.general.orthogonalSize;
    graph.clearColor = document.general.clearColor;
    graph.clearEnabled = document.general.clearEnabled;

    QHash<qint32, qsizetype> byId;
    for (qsizetype index = 0; index < document.objects.size(); ++index)
    {
        // 重复 id 以第一个为准，parent 引用总能落到一个确定的对象上
        if (!byId.contains(document.objects.at(index).id))
        {
            byId.insert(document.objects.at(index).id, index);
        }
    }
    QHash<qsizetype, WorldState> memo;
    // puppet 模型按路径缓存：同一份 `_puppet.mdl` 常被多个克隆对象引用，只解析一次
    QHash<QString, std::shared_ptr<const format::MdlFile>> puppetCache;

    for (qsizetype index = 0; index < document.objects.size(); ++index)
    {
        const format::SceneObject& object = document.objects.at(index);
        if (object.kind != format::SceneObjectKind::Image &&
            object.kind != format::SceneObjectKind::Particle)
        {
            skip(&graph, object,
                 QStringLiteral("不支持的对象类型（%1）").arg(kindName(object.kind)));
            continue;
        }
        const WorldState world = worldState(index, document, byId, &memo, 0);
        if (!world.visible)
        {
            skip(&graph, object, QStringLiteral("不可见"));
            continue;
        }
        if (!(object.alpha > 0.0))
        {
            skip(&graph, object, QStringLiteral("透明度为 0"));
            continue;
        }
        if (object.kind == format::SceneObjectKind::Particle)
        {
            // 粒子：preset → 材质 → 雪碧图纹理；帧数来自纹理旁的 `.tex-json`
            if (object.particle.isEmpty())
            {
                skip(&graph, object, QStringLiteral("粒子对象缺少 preset 路径"));
                continue;
            }
            const std::optional<QByteArray> presetBytes =
                reader ? reader(object.particle) : std::nullopt;
            if (!presetBytes.has_value())
            {
                skip(&graph, object, QStringLiteral("粒子 preset 缺失：%1").arg(object.particle));
                continue;
            }
            QString error;
            const std::optional<format::ParticlePreset> preset =
                format::parseParticlePreset(*presetBytes, &error);
            if (!preset.has_value())
            {
                skip(&graph, object, QStringLiteral("粒子 preset 无法解析：%1").arg(error));
                continue;
            }
            const std::optional<QByteArray> materialBytes = reader(preset->material);
            if (!materialBytes.has_value())
            {
                skip(&graph, object, QStringLiteral("粒子材质缺失：%1").arg(preset->material));
                continue;
            }
            const std::optional<format::MaterialDocument> material =
                format::parseMaterialDocument(*materialBytes, &error);
            if (!material.has_value() || material->passes.isEmpty() ||
                material->passes.constFirst().textures.isEmpty())
            {
                skip(&graph, object, QStringLiteral("粒子材质无法解析：%1").arg(error));
                continue;
            }
            const format::MaterialPass& pass = material->passes.constFirst();
            const QString texture = texturePathForName(pass.textures.constFirst());
            if (texture.isEmpty())
            {
                skip(&graph, object, QStringLiteral("粒子纹理名无效"));
                continue;
            }
            SceneLayer layer;
            layer.objectId = object.id;
            layer.name = object.name;
            layer.texturePath = texture;
            layer.transform = world.transform;
            layer.color = object.color;
            layer.alpha = qBound(0.0, object.alpha * object.particleInstance.alpha, 1.0);
            layer.blend = blendModeFromMaterial(pass.blending);
            if (!object.effects.isEmpty())
            {
                // 粒子按自身着色器绘制，effect 链不参与：记一条日志说明丢失了什么
                graph.skipped.append(QStringLiteral("#%1 %2：粒子图层的 effect 不支持，已忽略")
                                         .arg(object.id)
                                         .arg(object.name));
            }
            layer.particleInstance = object.particleInstance;
            layer.particle = std::make_shared<const format::ParticlePreset>(*preset);
            const std::optional<QByteArray> sheetBytes = reader(texture + QStringLiteral("-json"));
            if (sheetBytes.has_value())
            {
                const format::SpriteSheetInfo sheet = format::parseSpriteSheetInfo(*sheetBytes);
                layer.spriteFrames = sheet.frames;
                layer.spriteFrameRatio = sheet.frameRatio;
            }
            graph.layers.append(layer);
            continue;
        }
        const std::optional<QByteArray> modelBytes = reader ? reader(object.image) : std::nullopt;
        if (!modelBytes.has_value())
        {
            skip(&graph, object, QStringLiteral("模型缺失：%1").arg(object.image));
            continue;
        }
        QString error;
        const std::optional<format::ModelDocument> model =
            format::parseModelDocument(*modelBytes, &error);
        if (!model.has_value())
        {
            skip(&graph, object, QStringLiteral("模型无法解析：%1").arg(error));
            continue;
        }
        if (model->fullscreen || model->passthrough)
        {
            skip(&graph, object, QStringLiteral("全屏后处理层不支持"));
            continue;
        }
        const std::optional<QByteArray> materialBytes = reader(model->material);
        if (!materialBytes.has_value())
        {
            skip(&graph, object, QStringLiteral("材质缺失：%1").arg(model->material));
            continue;
        }
        const std::optional<format::MaterialDocument> material =
            format::parseMaterialDocument(*materialBytes, &error);
        if (!material.has_value() || material->passes.isEmpty())
        {
            skip(&graph, object, QStringLiteral("材质无法解析：%1").arg(error));
            continue;
        }
        const format::MaterialPass& pass = material->passes.constFirst();
        const QString texture =
            pass.textures.isEmpty() ? QString() : texturePathForName(pass.textures.constFirst());
        if (texture.isEmpty())
        {
            skip(&graph, object, QStringLiteral("基础纹理缺失或引用渲染目标"));
            continue;
        }

        SceneLayer layer;
        layer.objectId = object.id;
        layer.name = object.name;
        layer.texturePath = texture;
        layer.transform = world.transform;
        if (object.size.x() > 0.0F && object.size.y() > 0.0F)
        {
            layer.size = QSizeF(object.size.x(), object.size.y());
        }
        else if (model->width > 0 && model->height > 0)
        {
            layer.size = QSizeF(model->width, model->height);
        }
        layer.color = object.color;
        layer.alpha = qBound(0.0, object.alpha, 1.0);
        layer.blend = blendModeFromMaterial(pass.blending);
        // puppet：模型 json 引用骨骼动画文件。同一路径只解析一次（克隆对象共享同一份网格）；
        // 解析失败就按普通图片图层画，并让日志能查到原因（失败也缓存，告警只出一次）
        if (!model->puppet.isEmpty())
        {
            const auto cached = puppetCache.constFind(model->puppet);
            if (cached != puppetCache.constEnd())
            {
                layer.puppet = *cached;
            }
            else
            {
                std::shared_ptr<const format::MdlFile> parsed;
                const std::optional<QByteArray> puppetBytes = reader(model->puppet);
                if (!puppetBytes.has_value())
                {
                    qCWarning(lcSceneGraph).noquote()
                        << "puppet 模型缺失，按静态图层绘制：" << model->puppet;
                }
                else
                {
                    std::optional<format::MdlFile> puppet =
                        format::parseMdlFile(*puppetBytes, &error);
                    if (!puppet.has_value())
                    {
                        qCWarning(lcSceneGraph).noquote()
                            << "puppet 模型无法解析，按静态图层绘制：" << model->puppet << error;
                    }
                    else
                    {
                        parsed = std::make_shared<const format::MdlFile>(std::move(*puppet));
                    }
                }
                puppetCache.insert(model->puppet, parsed);
                layer.puppet = parsed;
            }
        }
        for (const format::SceneAnimationLayer& animationLayer : object.animationLayers)
        {
            layer.animationLayers.append(animationLayer);
        }
        for (const format::SceneEffect& effect : object.effects)
        {
            if (!effect.visible)
            {
                continue;
            }
            layer.hasEffects = true;
            layer.effects.append(effect);
        }
        graph.layers.append(layer);
    }
    return graph;
}

QMatrix4x4 coverProjection(const QSizeF& sceneSize, const QSize& targetSize)
{
    QMatrix4x4 matrix;
    if (sceneSize.isEmpty() || targetSize.isEmpty())
    {
        return matrix;
    }
    const qreal scale = qMax(static_cast<qreal>(targetSize.width()) / sceneSize.width(),
                             static_cast<qreal>(targetSize.height()) / sceneSize.height());
    const qreal visibleWidth = static_cast<qreal>(targetSize.width()) / scale;
    const qreal visibleHeight = static_cast<qreal>(targetSize.height()) / scale;
    const qreal left = (sceneSize.width() - visibleWidth) / 2.0;
    const qreal bottom = (sceneSize.height() - visibleHeight) / 2.0;
    // QMatrix4x4::ortho 把 bottom 参数映射到 y = -1：传入场景顶边，得到 y 向下的裁剪空间
    matrix.ortho(static_cast<float>(left), static_cast<float>(left + visibleWidth),
                 static_cast<float>(bottom + visibleHeight), static_cast<float>(bottom), -1.0F,
                 1.0F);
    return matrix;
}

QSize coverTextureLimit(const QSizeF& sceneSize, const QSize& limit)
{
    if (sceneSize.isEmpty() || limit.isEmpty())
    {
        return limit;
    }
    const qreal scale = qMax(static_cast<qreal>(limit.width()) / sceneSize.width(),
                             static_cast<qreal>(limit.height()) / sceneSize.height());
    if (!std::isfinite(scale) || scale <= 0.0)
    {
        return limit;
    }
    // 极端宽高比会算出很大的边长：先卡到纹理边长硬上限，避免溢出成非法尺寸
    const auto toEdge = [](qreal value) -> qint32
    {
        return qBound<qint32>(1, qCeil(qMin(value, static_cast<qreal>(rhi::kMaxTextureEdge))),
                              rhi::kMaxTextureEdge);
    };
    return QSize(toEdge(sceneSize.width() * scale), toEdge(sceneSize.height() * scale));
}

qsizetype animationFrameIndex(const QList<format::TexFrame>& frames, qint64 timeMs)
{
    if (frames.isEmpty())
    {
        return -1;
    }
    qreal total = 0.0;
    for (const format::TexFrame& frame : frames)
    {
        total += qMax(frame.durationMs, kMinAnimationFrameMs);
    }
    qreal position = std::fmod(static_cast<qreal>(qMax<qint64>(0, timeMs)), total);
    for (qsizetype index = 0; index < frames.size(); ++index)
    {
        const qreal duration = qMax(frames.at(index).durationMs, kMinAnimationFrameMs);
        if (position < duration)
        {
            return index;
        }
        position -= duration;
    }
    return frames.size() - 1;
}
}  // namespace my_dock::wallpaper::scene