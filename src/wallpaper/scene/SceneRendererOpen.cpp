/**
 * @file   SceneRendererOpen.cpp
 * @brief  SceneRenderer 的打开路径：选择后端、准备目标与外部目标共享。
 */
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
#include "wallpaper/source/WallpaperProject.hpp"


#include "wallpaper/scene/SceneRendererImpl.hpp"

namespace my_dock::wallpaper::scene
{
using namespace detail;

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
