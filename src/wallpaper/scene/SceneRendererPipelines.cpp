/**
 * @file   SceneRendererPipelines.cpp
 * @brief  SceneRenderer::Impl 的实现（管线与目标池）。
 */
#include "wallpaper/scene/SceneRendererImpl.hpp"

namespace my_dock::wallpaper::scene
{

    PipelineHandle SceneRenderer::Impl::pipelineFor(rhi::BlendMode blend, rhi::PixelFormat format, QString* error)
    {
        // 管线键要同时区分混合模式与目标格式：同一混合模式的 Rgba8 / Bgra8 管线不能互用；
        // 着色器程序只与混合模式有关，主 pass 用 programs[blend] 取，键不要跟着格式变
        const qint32 programKey = static_cast<qint32>(blend);
        const qint32 key = programKey * 8 + static_cast<qint32>(format);
        const auto found = pipelines.find(key);
        if (found != pipelines.end())
        {
            return found->second.get();
        }
        // Opaque / Normal 走预乘输出；Translucent / Additive 由混合因子乘 alpha
        const bool premultiplied =
            blend == rhi::BlendMode::Opaque || blend == rhi::BlendMode::Normal;
        rhi::ShaderProgram program = layerProgram(premultiplied);
        rhi::PipelineDesc desc;
        desc.blend = blend;
        desc.targetFormat = format;
        const PipelineHandle handle = device->createPipeline(desc, program, error);
        if (!handle.isValid())
        {
            return {};
        }
        programs.insert(programKey, program);
        pipelines.emplace(key, rhi::ScopedHandle<PipelineHandle>(device.get(), handle));
        return handle;
    }

    PipelineHandle SceneRenderer::Impl::pipelineForMesh(rhi::BlendMode blend, rhi::PixelFormat format, QString* error)
    {
        const qint32 programKey = static_cast<qint32>(blend);
        const qint32 key = programKey * 8 + static_cast<qint32>(format);
        const auto found = meshPipelines.find(key);
        if (found != meshPipelines.end())
        {
            return found->second.get();
        }
        const bool premultiplied =
            blend == rhi::BlendMode::Opaque || blend == rhi::BlendMode::Normal;
        rhi::ShaderProgram program = meshProgram(premultiplied, kMaxMeshBones);
        rhi::PipelineDesc desc;
        desc.blend = blend;
        desc.targetFormat = format;
        desc.meshInput = true;
        const PipelineHandle handle = device->createPipeline(desc, program, error);
        if (!handle.isValid())
        {
            return {};
        }
        meshPrograms.insert(programKey, program);
        meshPipelines.emplace(key, rhi::ScopedHandle<PipelineHandle>(device.get(), handle));
        return handle;
    }

    PipelineHandle SceneRenderer::Impl::pipelineForParticle(rhi::BlendMode blend, rhi::PixelFormat format,
                                       QString* error)
    {
        const qint32 programKey = static_cast<qint32>(blend);
        const qint32 key = programKey * 8 + static_cast<qint32>(format);
        const auto found = particlePipelines.find(key);
        if (found != particlePipelines.end())
        {
            return found->second.get();
        }
        const bool premultiplied =
            blend == rhi::BlendMode::Opaque || blend == rhi::BlendMode::Normal;
        rhi::ShaderProgram program = particleProgram(premultiplied);
        rhi::PipelineDesc desc;
        desc.blend = blend;
        desc.targetFormat = format;
        desc.particleInput = true;
        const PipelineHandle handle = device->createPipeline(desc, program, error);
        if (!handle.isValid())
        {
            return {};
        }
        particlePrograms.insert(programKey, program);
        particlePipelines.emplace(key, rhi::ScopedHandle<PipelineHandle>(device.get(), handle));
        return handle;
    }

    bool SceneRenderer::Impl::ensureCopyPipeline(QString* error)
    {
        if (copyPipeline.isValid())
        {
            return true;
        }
        copyProgram = layerProgram(false);
        rhi::PipelineDesc desc;
        desc.blend = rhi::BlendMode::Opaque;
        desc.targetFormat = rhi::PixelFormat::Rgba8;
        const PipelineHandle handle = device->createPipeline(desc, copyProgram, error);
        if (!handle.isValid())
        {
            return false;
        }
        copyPipeline = rhi::ScopedHandle<PipelineHandle>(device.get(), handle);
        return true;
    }

    PooledTarget* SceneRenderer::Impl::pooledTarget(EffectTargetKey key, QSize size, QString* error)
    {
        const auto found = effectTargets.find(key);
        if (found != effectTargets.end() && found->second.size == size)
        {
            return &found->second;
        }
        const qsizetype bytes = static_cast<qsizetype>(size.width()) * size.height() * 4;
        const qsizetype existing = found != effectTargets.end() ? found->second.bytes : 0;
        if (effectTargetBytes - existing + bytes > kMaxEffectTargetBytes)
        {
            qCWarning(lcSceneRenderer).noquote()
                << "effect 目标池超过字节预算，跳过目标" << size << "（已用" << effectTargetBytes
                << "字节，上限" << kMaxEffectTargetBytes << "）";
            setError(error, QStringLiteral("effect 中间目标超过场景预算（%1 MiB）")
                                .arg(kMaxEffectTargetBytes / (1024 * 1024)));
            return nullptr;
        }
        TargetHandle handle = device->createRenderTarget(size, rhi::PixelFormat::Rgba8, error);
        if (!handle.isValid())
        {
            return nullptr;
        }
        PooledTarget pooled;
        pooled.target = rhi::ScopedHandle<TargetHandle>(device.get(), handle);
        pooled.size = size;
        pooled.bytes = bytes;
        effectTargetBytes = effectTargetBytes - existing + bytes;
        effectTargets[key] = std::move(pooled);
        return &effectTargets[key];
    }
}  // namespace my_dock::wallpaper::scene
