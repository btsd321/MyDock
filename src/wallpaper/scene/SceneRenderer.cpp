/**
 * @file   SceneRenderer.cpp
 * @brief  SceneRenderer 实现：资源读取（scene.pkg / 松散目录 / WE assets）、纹理转换与上传、
 *         按图层录制绘制并回读成 ARGB32 预乘帧。
 *
 * @details
 * - 资源按「scene.pkg → 项目目录 → WE assets」的顺序查找；文件系统路径一律在根目录内解析，
 *   含 `..` 或绝对路径的引用被拒绝；
 * - 纹理：Rgba8888 原样上传全部 mip；BC1 / BC2 / BC3 在设备支持时原样上传，否则用
 *   `decodeBlockCompressed()` 解成 RGBA8；R8 展开为 (r, r, r, 255)，RG88 展开为 (r, r, r, g)；
 *   FreeImage 封装的 PNG / JPEG 用 QImageReader 解码后由后端生成 mip；
 * - GIF 纹理每张图像上传成一个纹理，按 `TexFrame` 的子矩形取 UV，按帧时长循环；
 * - 本文件不区分后端：坐标与回读方向由 rhi 契约统一。
 */
#include <QBuffer>
#include <QHash>
#include <QImageReader>
#include <QList>
#include <QLoggingCategory>
#include <QRectF>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include <QMatrix4x4>

#include "wallpaper/common/io/SceneAssetSource.hpp"
#include "wallpaper/common/render/rhi/RenderDevice.hpp"
#include "wallpaper/common/render/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/common/render/rhi/RenderValidation.hpp"
#include "wallpaper/common/shader/ShaderSource.hpp"
#include "wallpaper/common/shader/WeShaderTranslator.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/format/TexFile.hpp"
#include "wallpaper/scene/EffectChain.hpp"
#include "wallpaper/scene/ParticleSystem.hpp"
#include "wallpaper/scene/PuppetAnimator.hpp"
#include "wallpaper/scene/SceneGraph.hpp"
#include "wallpaper/scene/SceneRenderer.hpp"
#include "wallpaper/scene/SceneRendererImpl.hpp"
#include "wallpaper/source/WallpaperProject.hpp"

namespace my_dock::wallpaper::scene
{
Q_LOGGING_CATEGORY(lcSceneRenderer, "mydock.wallpaper.scene")
using namespace detail;

void SceneRenderer::close()
{
    m_impl.reset();
}

bool SceneRenderer::isOpen() const
{
    return m_impl != nullptr;
}

std::optional<RenderBackendKind> SceneRenderer::backend() const
{
    if (!m_impl)
    {
        return std::nullopt;
    }
    return m_impl->device->kind();
}

bool SceneRenderer::isAnimated() const
{
    return m_impl != nullptr && m_impl->animated;
}

QSize SceneRenderer::sceneSize() const
{
    return m_impl ? m_impl->sceneSize : QSize();
}

std::optional<QImage> SceneRenderer::render(const QSize& targetSize, qint64 timeMs, QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("场景未打开"));
        return std::nullopt;
    }
    if (targetSize.isEmpty() ||
        static_cast<qint64>(targetSize.width()) * targetSize.height() > kMaxBackdropFramePixels ||
        !rhi::validateRenderTarget(targetSize, rhi::PixelFormat::Rgba8, nullptr))
    {
        setError(
            error,
            QStringLiteral("输出尺寸非法：%1x%2").arg(targetSize.width()).arg(targetSize.height()));
        return std::nullopt;
    }
    Impl& impl = *m_impl;
    rhi::RenderDevice& device = *impl.device;
    if (!impl.target.isValid() || impl.targetSize != targetSize)
    {
        impl.target.reset();
        impl.target = rhi::ScopedHandle<TargetHandle>(
            &device, device.createRenderTarget(targetSize, rhi::PixelFormat::Rgba8, error));
        if (!impl.target.isValid())
        {
            return std::nullopt;
        }
        impl.targetSize = targetSize;
    }
    QImage frame;
    if (!renderFrame(impl.target.get(), targetSize, rhi::PixelFormat::Rgba8, timeMs, &frame, error))
    {
        return std::nullopt;
    }
    return frame;
}

bool SceneRenderer::renderFrame(rhi::TargetHandle output, QSize outputSize,
                                rhi::PixelFormat outputFormat, qint64 timeMs, QImage* out,
                                QString* error)
{
    Impl& impl = *m_impl;
    rhi::RenderDevice& device = *impl.device;
    // clearEnabled 为 false 时不清屏（`beginPass` 收到空 optional 即跳过清屏）
    const std::optional<QColor> clear =
        impl.graph.clearEnabled ? std::optional<QColor>(impl.graph.clearColor) : std::nullopt;
    // g_Frametime 用实际帧间隔：时间可以往回跳（播放器 seek），结果钳到 1 ms..500 ms
    const qreal frameSeconds =
        impl.lastFrameTimeMs >= 0
            ? qBound(0.001, static_cast<qreal>(timeMs - impl.lastFrameTimeMs) / 1000.0, 0.5)
            : 1.0 / 30.0;
    impl.lastFrameTimeMs = timeMs;
    // effect 链要各自开 pass，必须在主目标 pass 之外先跑完，结果留到主 pass 里贴图
    QHash<qsizetype, LayerDrawInput> effectInputs;
    for (size_t layerIndex = 0; layerIndex < impl.layers.size(); ++layerIndex)
    {
        const PreparedLayer& prepared = impl.layers.at(static_cast<size_t>(layerIndex));
        if (prepared.effects.isEmpty())
        {
            continue;
        }
        LayerDrawInput input;
        if (!impl.runEffects(static_cast<qint32>(layerIndex), prepared,
                             effectTargetSize(prepared.layer.size), timeMs, frameSeconds, &input,
                             error))
        {
            // 运行期失败只影响该图层的 effect：这一帧按基础纹理绘制，不丢掉整帧
            qCWarning(lcSceneRenderer).noquote()
                << "图层" << prepared.layer.objectId << "的 effect 链执行失败，按基础纹理绘制："
                << (error != nullptr ? *error : QString());
            continue;
        }
        effectInputs.insert(layerIndex, input);
    }
    if (!device.beginPass(output, clear))
    {
        setError(error, QStringLiteral("开始渲染 pass 失败"));
        return false;
    }
    const QMatrix4x4 projection = coverProjection(QSizeF(impl.sceneSize), outputSize);
    for (size_t layerIndex = 0; layerIndex < impl.layers.size(); ++layerIndex)
    {
        const PreparedLayer& prepared = impl.layers.at(static_cast<size_t>(layerIndex));
        const SceneLayer& layer = prepared.layer;
        const TextureAsset& asset = *prepared.asset;
        const qint32 key = static_cast<qint32>(layer.blend);
        if (prepared.particle != nullptr)
        {
            // 粒子图层：按绝对步数推进模拟 → 生成四边形顶点 → 更新缓冲 → 按顶点缓冲绘制
            ParticleRuntime& runtime = *prepared.particle;
            // 目标步数只由场景时间决定：时间回退就重建后重放到同一总步数，正序推进只补差额，
            // 两条路径执行的步序列完全相同，同一 timeMs 的渲染结果逐像素一致
            constexpr qreal kParticleStepsPerSecond = 60.0;
            // 目标步数不设上限（否则播到某一刻就再也不推进）；只把「单次补步」夹到 10 秒，
            // 时间跳得再远也不一次补几千步
            constexpr qint32 kMaxCatchUpSteps = 600;
            const qint64 elapsedSteps = static_cast<qint64>(
                static_cast<qreal>(qMax<qint64>(0, timeMs)) * (kParticleStepsPerSecond / 1000.0));
            const qint64 wantedSteps = static_cast<qint64>(runtime.prewarmSteps) + elapsedSteps;
            if (wantedSteps < runtime.system.steps())
            {
                runtime.system = ParticleSystem(*runtime.preset, runtime.instance, runtime.seed);
            }
            const qint64 pending = wantedSteps - runtime.system.steps();
            if (pending > 0)
            {
                runtime.system.advanceSteps(
                    static_cast<qint32>(qMin<qint64>(kMaxCatchUpSteps, pending)));
            }
            // WE 的 `animationmode`：`randomframe` 时每个粒子固定显示出生时随机选的一帧
            // （官方文档：Random frame 模式下每个粒子只显示一帧），`sequence` 才按年龄播放
            const bool randomFrame = runtime.preset != nullptr &&
                                     runtime.preset->animationMode.compare(
                                         QLatin1String("randomframe"), Qt::CaseInsensitive) == 0;
            QByteArray vertices;
            vertices.reserve(runtime.system.particles().size() * 6 * rhi::kParticleVertexBytes);
            for (const ParticleState& particle : runtime.system.particles())
            {
                appendParticleQuad(
                    &vertices, particle, layer.spriteFrames, layer.spriteFrameSize,
                    asset.images.front().textureSize, asset.images.front().imageSize,
                    runtime.preset != nullptr ? runtime.preset->sequenceMultiplier : 1.0,
                    randomFrame, layer.color, layer.alpha);
            }
            runtime.vertexCount = static_cast<qint32>(vertices.size() / rhi::kParticleVertexBytes);
            if (vertices.isEmpty())
            {
                continue;
            }
            const rhi::PipelineHandle pipeline =
                impl.pipelineForParticle(layer.blend, outputFormat, error);
            if (!pipeline.isValid())
            {
                device.endPass();
                return false;
            }
            if (!impl.device->updateBuffer(runtime.vertices.get(), vertices, error))
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子顶点更新失败，跳过本帧：" << layer.objectId << "："
                    << (error != nullptr ? *error : QStringLiteral("未知原因"));
                continue;
            }
            const rhi::ShaderProgram& program = impl.particlePrograms[key];
            rhi::DrawCall call;
            call.pipeline = pipeline;
            call.textures[0] = asset.images.front().texture.get();
            call.uniformData = QByteArray(program.uniformBlockBytes, '\0');
            const QMatrix4x4 mvp = projection * layer.transform;
            writeUniform(program, QStringLiteral("g_ModelViewProjectionMatrix"), mvp.constData(),
                         16, &call.uniformData);
            call.vertexBuffer = runtime.vertices.get();
            call.indexCount = 0;
            call.vertexCount = runtime.vertexCount;
            device.draw(call);
            continue;
        }
        // puppet 图层走网格绘制（顶点缓冲），其余按顶点着色器生成的四边形绘制
        const bool mesh = prepared.mesh != nullptr;
        const rhi::ShaderProgram& program = mesh ? impl.meshPrograms[key] : impl.programs[key];
        // 主 pass 的管线随输出格式变化：共享纹理（Bgra8）与内部目标（Rgba8）各一套
        const rhi::PipelineHandle pipeline =
            mesh ? impl.pipelineForMesh(layer.blend, outputFormat, error)
                 : impl.pipelineFor(layer.blend, outputFormat, error);
        if (!pipeline.isValid())
        {
            device.endPass();
            return false;
        }

        // 有 effect 的图层用预先算好的链输出贴图；其余直接贴基础纹理
        LayerDrawInput input;
        if (effectInputs.contains(layerIndex))
        {
            input = effectInputs.value(layerIndex);
        }
        else
        {
            // 静态纹理取有效区域；GIF 取当前帧的子矩形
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
            input.texture = image->texture.get();
            input.uv = uv;
        }
        const QRectF& uv = input.uv;

        QMatrix4x4 mvp = projection * layer.transform;
        if (!mesh)
        {
            // 四边形顶点在 [-0.5,0.5] 的单位空间，按图层尺寸放大；网格顶点本身就是模型像素坐标
            mvp.scale(static_cast<float>(layer.size.width()),
                      static_cast<float>(layer.size.height()), 1.0F);
        }
        const std::array<float, 4> color{
            static_cast<float>(layer.color.redF()), static_cast<float>(layer.color.greenF()),
            static_cast<float>(layer.color.blueF()), static_cast<float>(layer.alpha)};
        const std::array<float, 4> uvRect{static_cast<float>(uv.x()), static_cast<float>(uv.y()),
                                          static_cast<float>(uv.width()),
                                          static_cast<float>(uv.height())};

        rhi::DrawCall call;
        call.pipeline = pipeline;
        call.textures[0] = input.texture;
        call.uniformData = QByteArray(program.uniformBlockBytes, '\0');
        // QMatrix4x4 按列主序存放，与 GLSL std140 的 mat4 默认布局一致
        writeUniform(program, QStringLiteral("g_ModelViewProjectionMatrix"), mvp.constData(), 16,
                     &call.uniformData);
        writeUniform(program, QStringLiteral("g_Color"), color.data(), 4, &call.uniformData);
        writeUniform(program, QStringLiteral("g_UvRect"), uvRect.data(), 4, &call.uniformData);
        if (mesh)
        {
            call.vertexBuffer = prepared.mesh->vertices.get();
            call.indexBuffer = prepared.mesh->indices.get();
            call.indexCount = prepared.mesh->indexCount;
            // 骨骼蒙皮：按动画层求每骨蒙皮矩阵，写进 uniform 块的 g_Bones（列主序 mat4 数组）。
            // 图层没有动画层时蒙皮矩阵等于单位阵，顶点保持 rest 姿势。
            if (prepared.layer.puppet != nullptr && !prepared.layer.puppet->bones.isEmpty())
            {
                const QList<QMatrix4x4> skins =
                    puppetSkinMatrices(*prepared.layer.puppet, prepared.layer.animationLayers,
                                       static_cast<qreal>(timeMs), prepared.mesh->restInverse);
                const qint32 boneCount = static_cast<qint32>(
                    qMin<qsizetype>(skins.size(), static_cast<qsizetype>(kMaxMeshBones)));
                QByteArray bones(static_cast<qsizetype>(boneCount) * 64, '\0');
                for (qint32 bone = 0; bone < boneCount; ++bone)
                {
                    std::memcpy(bones.data() + static_cast<qsizetype>(bone) * 64,
                                skins.at(bone).constData(), 64);
                }
                writeUniform(program, QStringLiteral("g_Bones"),
                             reinterpret_cast<const float*>(bones.constData()), boneCount * 16,
                             &call.uniformData);
            }
        }
        device.draw(call);
    }
    device.endPass();

    if (out == nullptr)
    {
        // 直出路径：提交并等待 GPU 写完，由消费端读取共享纹理
        return device.flush(error);
    }
    QImage image;
    if (!device.readback(output, &image, error))
    {
        return false;
    }
    *out = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    return true;
}
}  // namespace my_dock::wallpaper::scene
