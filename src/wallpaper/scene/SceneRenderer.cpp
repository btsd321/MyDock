/**
 * @file   SceneRenderer.cpp
 * @brief  SceneRenderer 的对外入口：生命周期、打开场景、渲染成内存帧或外部目标。
 *
 * @details
 * - 移动语义把设备与资源一并转走，源对象变为未打开状态；拷贝被禁止（持有独占句柄）；
 * - `open()` 按偏好创建渲染后端，失败时保持未打开状态并给出原因；
 * - 渲染有两条出口：`render()` 画到内部目标再回读成 ARGB32 预乘帧，`renderToExternal()` 直接
 *   画到调用方给的共享纹理目标上（窗口呈现方式用这条，省掉一次回读）；
 * - 本文件不区分后端：坐标与回读方向由 rhi 契约统一。
 *
 * 资源查找、纹理与网格上传、图层准备、效果链与管线缓存在 `SceneRendererImpl.cpp`；
 * 「字节 → 纹理」的转换在 `SceneTextureUploader.cpp`。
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

SceneRenderer::SceneRenderer() = default;

SceneRenderer::~SceneRenderer() = default;

SceneRenderer::SceneRenderer(SceneRenderer&& other) noexcept = default;

SceneRenderer& SceneRenderer::operator=(SceneRenderer&& other) noexcept = default;

bool SceneRenderer::open(const SceneSource& source, RenderBackendPreference preference,
                         QString* error)
{
    close();
    auto impl = std::make_unique<Impl>();
    impl->textureLimit = m_textureLimit;
    // 资源读取器负责 scene.pkg 与三种来源的定位；失败原因由它写回 error
    if (!impl->assets.open(source, error))
    {
        return false;
    }

    // 场景主文件名取 project.json 的 file；缺失或不是 json 时用 scene.json
    QString sceneFile = kDefaultSceneFile;
    if (const std::optional<QByteArray> projectBytes =
            impl->assets.readProjectFile(QStringLiteral("project.json")))
    {
        const std::optional<wallpaper::source::WallpaperProject> project =
            wallpaper::source::parseWallpaperProject(*projectBytes, nullptr);
        if (project.has_value() &&
            project->file.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive))
        {
            sceneFile = project->file;
        }
    }
    std::optional<QByteArray> sceneBytes = impl->assets.read(sceneFile);
    if (!sceneBytes.has_value() && sceneFile != kDefaultSceneFile)
    {
        sceneBytes = impl->assets.read(kDefaultSceneFile);
    }
    if (!sceneBytes.has_value())
    {
        setError(error, QStringLiteral("找不到场景文件：%1").arg(sceneFile));
        return false;
    }
    const std::optional<format::SceneDocument> document =
        format::parseSceneDocument(*sceneBytes, error);
    if (!document.has_value())
    {
        return false;
    }

    const Impl* reader = impl.get();
    impl->graph = buildSceneGraph(*document,
                                  [reader](const QString& path)
                                  {
                                      return reader->assets.read(path);
                                  });
    if (impl->graph.layers.isEmpty())
    {
        setError(error, QStringLiteral("场景没有可渲染的图层"));
        return false;
    }
    // cover 投影在宽高比不同时会把场景等比放大后居中裁切：全屏图层的四边形按
    // `构图 × coverScale` 光栅化，比输出帧更大，上限要跟着换算，否则裁切方向上的
    // 采样密度会低于 1:1
    impl->textureLimit = coverTextureLimit(QSizeF(impl->graph.sceneSize), impl->textureLimit);

    QString deviceError;
    impl->device = rhi::createPreferredRenderDevice(preference, &deviceError);
    if (!impl->device)
    {
        setError(error, QStringLiteral("渲染设备不可用：%1").arg(deviceError));
        return false;
    }

    for (const SceneLayer& layer : std::as_const(impl->graph.layers))
    {
        QString textureError;
        const TextureAsset* asset = impl->loadTexture(layer.texturePath, false, &textureError);
        if (asset == nullptr)
        {
            qCWarning(lcSceneRenderer).noquote()
                << "跳过图层" << layer.objectId << layer.name << "：" << textureError;
            continue;
        }
        if (!impl->pipelineFor(layer.blend, rhi::PixelFormat::Rgba8, &textureError).isValid())
        {
            setError(error, QStringLiteral("图层管线创建失败：%1").arg(textureError));
            return false;
        }
        PreparedLayer prepared;
        prepared.layer = layer;
        prepared.asset = asset;
        if (prepared.layer.size.isEmpty())
        {
            // 用声明尺寸而不是解码尺寸：缩小解码过的图层在场景里仍是原来的大小
            prepared.layer.size = QSizeF(asset->images.front().declaredSize);
        }
        impl->animated = impl->animated || !asset->frames.isEmpty();
        if (prepared.layer.particle != nullptr)
        {
            const quint32 seed = static_cast<quint32>(prepared.layer.objectId);
            auto runtime = std::make_unique<ParticleRuntime>(ParticleRuntime{
                ParticleSystem(*prepared.layer.particle, prepared.layer.particleInstance, seed),
                prepared.layer.particle, prepared.layer.particleInstance, seed,
                rhi::ScopedHandle<rhi::BufferHandle>{}, 0, 0});
            runtime->prewarmSteps = runtime->system.steps();
            if (!runtime->system.usesSpriteRenderer())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子图层只支持 sprite 渲染器，跳过：" << prepared.layer.objectId << "："
                    << prepared.layer.name;
                continue;
            }
            if (runtime->system.truncated())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子数超过模拟上限，只画前" << runtime->system.maxCount() << "个："
                    << prepared.layer.objectId;
            }
            for (const QString& name : runtime->system.unsupported())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子系统有未实现的名字，按已实现部分绘制：" << name << "（图层"
                    << prepared.layer.objectId << "）";
            }
            // 顶点缓冲按上限预分配：每个粒子 6 个顶点，之后每帧只 updateBuffer 不重建
            const qint32 capacityVertices = qMax(6, runtime->system.maxCount() * 6);
            const QByteArray zeros(capacityVertices * rhi::kParticleVertexBytes, '\0');
            const rhi::BufferHandle handle = impl->device->createBuffer(
                rhi::BufferKind::Vertex, zeros, rhi::kParticleVertexBytes, &textureError);
            if (!handle.isValid())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子顶点缓冲创建失败，跳过图层：" << prepared.layer.objectId << "："
                    << textureError;
                continue;
            }
            runtime->vertices = rhi::ScopedHandle<rhi::BufferHandle>(impl->device.get(), handle);
            if (runtime->system.animated())
            {
                // 粒子会动：场景要持续出帧
                impl->animated = true;
            }
            prepared.particle = runtime.get();
            impl->particleRuntimes.push_back(std::move(runtime));
        }
        if (prepared.layer.puppet != nullptr)
        {
            const qsizetype boneCount = prepared.layer.puppet->bones.size();
            if (prepared.layer.hasEffects)
            {
                // effect 链按整张纹理工作，网格图层不参与 effect：这类图层按静态贴图绘制
                qCWarning(lcSceneRenderer).noquote() << "puppet 图层" << prepared.layer.objectId
                                                     << "同时挂了 effect，按静态贴图绘制";
            }
            else if (boneCount > kMaxMeshBones)
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "puppet 骨骼数超过着色器容量（" << boneCount << " > " << kMaxMeshBones
                    << "），按静态贴图绘制";
            }
            else
            {
                prepared.mesh = impl->meshFor(*prepared.layer.puppet, &textureError);
                if (prepared.mesh == nullptr)
                {
                    qCWarning(lcSceneRenderer).noquote()
                        << "puppet 网格上传失败，按静态贴图绘制：" << prepared.layer.objectId
                        << "：" << textureError;
                }
                else if (puppetLayersAnimate(*prepared.layer.puppet,
                                             prepared.layer.animationLayers))
                {
                    // 图层真的会动：场景要持续出帧，不能按静态场景只出一帧
                    impl->animated = true;
                }
            }
        }
        if (!impl->prepareEffects(prepared, &textureError))
        {
            setError(error, QStringLiteral("图层 effect 准备失败：%1").arg(textureError));
            return false;
        }
        impl->layers.push_back(std::move(prepared));
    }
    impl->animated = impl->animated || impl->effectsAnimated;
    if (impl->layers.empty())
    {
        setError(error, QStringLiteral("场景的图层纹理全部无法加载"));
        return false;
    }

    impl->sceneSize = impl->graph.sceneSize;
    if (impl->sceneSize.isEmpty())
    {
        impl->sceneSize = impl->layers.front().layer.size.toSize();
    }
    if (impl->sceneSize.isEmpty())
    {
        setError(error, QStringLiteral("无法确定场景构图尺寸"));
        return false;
    }
    qCInfo(lcSceneRenderer).noquote()
        << "场景已打开：" << impl->layers.size() << "个图层，跳过" << impl->graph.skipped.size()
        << "个对象，构图" << impl->sceneSize << "，后端" << impl->device->description();
    // puppet 统计：有多少图层走了网格绘制、多少个退回静态贴图（退回原因已在上面逐条记过）
    qsizetype puppetLayers = 0;
    qsizetype meshLayers = 0;
    for (const PreparedLayer& prepared : impl->layers)
    {
        if (prepared.layer.puppet != nullptr)
        {
            ++puppetLayers;
        }
        if (prepared.mesh != nullptr)
        {
            ++meshLayers;
        }
    }
    if (puppetLayers > 0)
    {
        qCInfo(lcSceneRenderer).noquote()
            << "puppet 图层" << puppetLayers << "个，其中网格绘制" << meshLayers << "个";
    }
    m_impl = std::move(impl);
    return true;
}

void SceneRenderer::setTextureSizeLimit(QSize limit)
{
    m_textureLimit = limit;
}

bool SceneRenderer::prepareExternalTargets(const QList<void*>& sharedHandles, QSize frameSize,
                                           QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("场景未打开"));
        return false;
    }
    if (sharedHandles.isEmpty() || frameSize.isEmpty())
    {
        setError(error, QStringLiteral("外部目标参数为空"));
        return false;
    }
    Impl& impl = *m_impl;
    // 重建前先释放上一批目标：句柄随环重建失效，旧目标不再有用
    for (const rhi::TargetHandle target : std::as_const(impl.externalTargets))
    {
        impl.device->destroy(target);
    }
    impl.externalTargets.clear();
    impl.externalSize = frameSize;
    for (void* handle : sharedHandles)
    {
        QString importError;
        const rhi::TargetHandle target = impl.device->createImportedTarget(
            frameSize, rhi::PixelFormat::Bgra8, handle, &importError);
        if (!target.isValid())
        {
            for (const rhi::TargetHandle created : std::as_const(impl.externalTargets))
            {
                impl.device->destroy(created);
            }
            impl.externalTargets.clear();
            setError(error, QStringLiteral("共享纹理导入失败：%1").arg(importError));
            return false;
        }
        impl.externalTargets.append(target);
    }
    return true;
}

bool SceneRenderer::hasExternalTargets() const
{
    return m_impl != nullptr && !m_impl->externalTargets.isEmpty();
}

bool SceneRenderer::renderToExternal(qint32 index, qint64 timeMs, QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("场景未打开"));
        return false;
    }
    Impl& impl = *m_impl;
    if (index < 0 || index >= static_cast<qint32>(impl.externalTargets.size()))
    {
        setError(error, QStringLiteral("外部目标下标越界：%1").arg(index));
        return false;
    }
    return renderFrame(impl.externalTargets.at(index), impl.externalSize, rhi::PixelFormat::Bgra8,
                       timeMs, nullptr, error);
}

}  // namespace my_dock::wallpaper::scene
