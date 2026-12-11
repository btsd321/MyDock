/**
 * @file   SceneRendererEffects.cpp
 * @brief  SceneRenderer::Impl 的实现（效果链）。
 */
#include "wallpaper/scene/SceneRendererImpl.hpp"

namespace my_dock::wallpaper::scene
{

    bool SceneRenderer::Impl::prepareEffects(PreparedLayer& prepared, QString* error)
    {
        if (prepared.layer.effects.isEmpty() || !ensureCopyPipeline(error))
        {
            return prepared.layer.effects.isEmpty();
        }
        const AssetReader reader = [this](const QString& path)
        {
            return assets.read(path);
        };
        qint32 planned = 0;
        for (const format::SceneEffect& effect : std::as_const(prepared.layer.effects))
        {
            if (planned >= kMaxLayerEffects)
            {
                qCInfo(lcSceneRenderer).noquote()
                    << "图层" << prepared.layer.objectId << "的 effect 超过" << kMaxLayerEffects
                    << "个，其余跳过";
                break;
            }
            QString planError;
            const std::optional<EffectPlan> plan =
                planEffect(effect, reader, &programCache, &planError);
            if (!plan.has_value())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "跳过 effect" << effect.file << "（对象" << prepared.layer.objectId << "）："
                    << planError;
                continue;
            }
            PreparedEffect effectOut;
            effectOut.id = plan->id;
            effectOut.file = plan->file;
            effectOut.fbos = plan->fbos;
            effectOut.usesTime = plan->usesTime;
            bool ok = true;
            for (const EffectPassPlan& passPlan : plan->passes)
            {
                const QString& cacheKey = passPlan.program.program.cacheKey;
                if (effectPipelineFailures.contains(cacheKey))
                {
                    qCWarning(lcSceneRenderer).noquote()
                        << "跳过 effect" << effect.file << "的 pass："
                        << effectPipelineFailures.value(cacheKey);
                    ok = false;
                    break;
                }
                const auto cached = effectPipelines.find(cacheKey);
                PipelineHandle pipeline{};
                if (cached != effectPipelines.end())
                {
                    pipeline = cached->second.get();
                }
                else
                {
                    rhi::PipelineDesc desc;
                    desc.blend = rhi::BlendMode::Opaque;
                    desc.targetFormat = rhi::PixelFormat::Rgba8;
                    QString pipelineError;
                    pipeline =
                        device->createPipeline(desc, passPlan.program.program, &pipelineError);
                    if (!pipeline.isValid())
                    {
                        effectPipelineFailures.insert(cacheKey, pipelineError);
                        qCWarning(lcSceneRenderer).noquote()
                            << "跳过 effect" << effect.file << "的 pass：" << pipelineError;
                        ok = false;
                        break;
                    }
                    effectPipelines.emplace(
                        cacheKey, rhi::ScopedHandle<PipelineHandle>(device.get(), pipeline));
                }
                PreparedEffectPass preparedPass;
                preparedPass.plan = passPlan;
                preparedPass.pipeline = pipeline;
                for (qint32 slot = 0; slot < rhi::kMaxTextureSlots; ++slot)
                {
                    const EffectInput& input = passPlan.inputs.at(static_cast<size_t>(slot));
                    if (input.kind != EffectInputKind::Asset)
                    {
                        continue;
                    }
                    for (const QString& candidate : input.assetPaths)
                    {
                        QString assetError;
                        const TextureAsset* asset = loadTexture(candidate, true, &assetError);
                        if (asset != nullptr)
                        {
                            preparedPass.assets[static_cast<size_t>(slot)] = asset;
                            break;
                        }
                    }
                    if (preparedPass.assets[static_cast<size_t>(slot)] == nullptr)
                    {
                        // 纹理缺失不丢弃整个 effect：该槽按默认纹理绘制，但要让日志能查到
                        qCWarning(lcSceneRenderer).noquote()
                            << "effect" << effect.file << "的纹理槽" << slot << "找不到资源："
                            << input.assetPaths.join(QStringLiteral(", "));
                    }
                }
                effectOut.passes.append(preparedPass);
            }
            if (!ok || effectOut.passes.isEmpty())
            {
                continue;
            }
            ++planned;
            effectsAnimated = effectsAnimated || effectOut.usesTime;
            prepared.effects.append(effectOut);
        }
        return true;
    }

    bool SceneRenderer::Impl::drawLayerInto(const TextureAsset& asset, EffectTargetKey key, QSize size, qint64 timeMs,
                       QString* error)
    {
        PooledTarget* pooled = pooledTarget(key, size, error);
        if (pooled == nullptr || !ensureCopyPipeline(error))
        {
            return false;
        }
        const auto found = effectTargets.find(key);
        if (found == effectTargets.end() ||
            !device->beginPass(pooled->target.get(), std::optional<QColor>()))
        {
            setError(error, QStringLiteral("开始 effect 目标 pass 失败"));
            return false;
        }
        const UploadedImage* image = &asset.images.front();
        QRectF uv = imageUv(*image);
        const qsizetype frameIndex = animationFrameIndex(asset.frames, timeMs);
        if (frameIndex >= 0)
        {
            const format::TexFrame& frame = asset.frames.at(frameIndex);
            if (frame.imageId >= 0 && static_cast<size_t>(frame.imageId) < asset.images.size())
            {
                image = &asset.images.at(static_cast<size_t>(frame.imageId));
                uv = frameUv(frame, *image);
            }
        }
        // 内置图层着色器把四边形映射到 NDC ±0.5，并让纹理第 0 行落在 y = -1 一侧
        // （见 `layerProgram()`）；拷贝 pass 要把它铺满整个目标：x 放大 2 倍、y 反向放大 2 倍。
        QMatrix4x4 mvp;
        mvp.scale(2.0F, -2.0F, 1.0F);
        const std::array<float, 4> color{1.0F, 1.0F, 1.0F, 1.0F};
        rhi::DrawCall call;
        call.pipeline = copyPipeline.get();
        call.textures[0] = image->texture.get();
        call.uniformData = QByteArray(copyProgram.uniformBlockBytes, '\0');
        writeUniform(copyProgram, QStringLiteral("g_ModelViewProjectionMatrix"), mvp.constData(),
                     16, &call.uniformData);
        writeUniform(copyProgram, QStringLiteral("g_Color"), color.data(), 4, &call.uniformData);
        const std::array<float, 4> uvRect{static_cast<float>(uv.x()), static_cast<float>(uv.y()),
                                          static_cast<float>(uv.width()),
                                          static_cast<float>(uv.height())};
        writeUniform(copyProgram, QStringLiteral("g_UvRect"), uvRect.data(), 4, &call.uniformData);
        device->draw(call);
        device->endPass();
        return true;
    }

    bool SceneRenderer::Impl::runEffects(qint32 layerIndex, const PreparedLayer& prepared, QSize baseSize, qint64 timeMs,
                    qreal frameSeconds, LayerDrawInput* out, QString* error)
    {
        // FBO 目标按「effect 序号 + FBO 名」分槽：FBO 名只在声明它的 effect 内有意义，
        // 两个 effect 各声明一个同名 FBO 时必须是两个不同的目标
        QHash<QString, qint32> fboSlots;
        for (qsizetype effectIndex = 0; effectIndex < prepared.effects.size(); ++effectIndex)
        {
            for (const EffectFboPlan& fbo : prepared.effects.at(effectIndex).fbos)
            {
                const QString key = QStringLiteral("%1/%2").arg(effectIndex).arg(fbo.name);
                if (!fboSlots.contains(key))
                {
                    fboSlots.insert(key, static_cast<qint32>(fboSlots.size()));
                }
            }
        }
        qint32 currentSlot = 0;
        if (!drawLayerInto(*prepared.asset, EffectTargetKey{layerIndex, 0}, baseSize, timeMs,
                           error))
        {
            return false;
        }
        TextureHandle currentTexture{};
        QSize currentSize = baseSize;
        {
            const auto found = effectTargets.find(EffectTargetKey{layerIndex, 0});
            if (found == effectTargets.end())
            {
                return false;
            }
            currentTexture = device->targetTexture(found->second.target.get());
        }
        for (qsizetype effectIndex = 0; effectIndex < prepared.effects.size(); ++effectIndex)
        {
            const PreparedEffect& effect = prepared.effects.at(effectIndex);
            const auto fboIndex = [&effect](const QString& name) -> qint32
            {
                for (qsizetype index = 0; index < effect.fbos.size(); ++index)
                {
                    if (effect.fbos.at(index).name == name)
                    {
                        return static_cast<qint32>(index);
                    }
                }
                return -1;
            };
            // FBO 名只在声明它的 effect 内有效，池槽按「effect 序号 + 名字」定位
            const auto fboPoolSlot = [&fboSlots, effectIndex](const QString& name) -> qint32
            {
                return kFboPoolSlotBase +
                       fboSlots.value(QStringLiteral("%1/%2").arg(effectIndex).arg(name));
            };
            // `previous` 在整个 effect 内固定指向进入该 effect 时的链输出
            const TextureHandle effectInputTexture = currentTexture;
            const QSize effectInputSize = currentSize;
            const qint32 effectInputSlot = currentSlot;
            for (const PreparedEffectPass& pass : std::as_const(effect.passes))
            {
                qint32 targetSlot = -1;
                QSize passTargetSize = baseSize;
                if (pass.plan.target.isEmpty())
                {
                    for (qint32 slot = 0; slot < kPingTargetCount; ++slot)
                    {
                        if (slot != currentSlot && slot != effectInputSlot)
                        {
                            targetSlot = slot;
                            break;
                        }
                    }
                    if (targetSlot < 0)
                    {
                        setError(error, QStringLiteral("effect %1（%2）的目标池没有空闲槽")
                                            .arg(effect.id)
                                            .arg(effect.file));
                        return false;
                    }
                }
                else
                {
                    const qint32 index = fboIndex(pass.plan.target);
                    if (index < 0)
                    {
                        continue;
                    }
                    targetSlot = fboPoolSlot(pass.plan.target);
                    passTargetSize = fboSize(baseSize, effect.fbos.at(index).scale);
                }
                PooledTarget* pooled =
                    pooledTarget(EffectTargetKey{layerIndex, targetSlot}, passTargetSize, error);
                if (pooled == nullptr)
                {
                    // pooledTarget() 已经写了具体原因（创建失败或超出目标池字节预算）
                    return false;
                }
                if (!device->beginPass(pooled->target.get(), std::optional<QColor>()))
                {
                    setError(error, QStringLiteral("effect %1（%2）开始 pass 失败")
                                        .arg(effect.id)
                                        .arg(effect.file));
                    return false;
                }
                rhi::DrawCall call;
                call.pipeline = pass.pipeline;
                call.uniformData = pass.plan.baseUniforms;
                writeEffectBuiltins(pass.plan.program, timeMs, frameSeconds, passTargetSize,
                                    &call.uniformData);
                for (qint32 slot = 0; slot < rhi::kMaxTextureSlots; ++slot)
                {
                    const EffectInput& input = pass.plan.inputs.at(static_cast<size_t>(slot));
                    TextureHandle texture{};
                    QSize textureSize;
                    QSize imageSize;
                    switch (input.kind)
                    {
                        case EffectInputKind::Previous:
                            texture = effectInputTexture;
                            textureSize = effectInputSize;
                            break;
                        case EffectInputKind::Current:
                            texture = currentTexture;
                            textureSize = currentSize;
                            break;
                        case EffectInputKind::Asset:
                        {
                            const TextureAsset* asset = pass.assets.at(static_cast<size_t>(slot));
                            if (asset != nullptr && !asset->images.empty())
                            {
                                texture = asset->images.front().texture.get();
                                textureSize = asset->images.front().textureSize;
                                imageSize = asset->images.front().imageSize;
                            }
                            break;
                        }
                        case EffectInputKind::Fbo:
                        {
                            const qint32 boundIndex = fboIndex(input.fbo);
                            if (boundIndex >= 0)
                            {
                                const qint32 boundSlot = fboPoolSlot(input.fbo);
                                const auto found =
                                    effectTargets.find(EffectTargetKey{layerIndex, boundSlot});
                                if (found != effectTargets.end())
                                {
                                    texture = device->targetTexture(found->second.target.get());
                                    textureSize = found->second.size;
                                }
                            }
                            break;
                        }
                        case EffectInputKind::None:
                        default:
                            break;
                    }
                    call.textures[static_cast<size_t>(slot)] = texture;
                    if (texture.isValid() && textureSize.isValid())
                    {
                        writeTextureResolution(pass.plan.program, slot, textureSize, imageSize,
                                               &call.uniformData);
                    }
                }
                device->draw(call);
                device->endPass();
                currentSlot = targetSlot;
                currentSize = passTargetSize;
                const auto found = effectTargets.find(EffectTargetKey{layerIndex, targetSlot});
                if (found != effectTargets.end())
                {
                    currentTexture = device->targetTexture(found->second.target.get());
                }
            }
        }
        if (!currentTexture.isValid())
        {
            return false;
        }
        out->texture = currentTexture;
        out->uv = QRectF(0.0, 0.0, 1.0, 1.0);
        return true;
    }
}  // namespace my_dock::wallpaper::scene
