/**
 * @file   SceneRendererImpl.hpp
 * @brief  SceneRenderer 的实现结构体：设备、缓存与效果链的状态。
 */
#pragma once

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

#include "wallpaper/scene/detail/SceneRendererTypes.hpp"

namespace my_dock::wallpaper::scene
{
using namespace detail;

/**
 * @brief SceneRenderer 的内部状态。
 * @note 成员按声明逆序析构：句柄先于设备释放。
 */
struct SceneRenderer::Impl
{
    rhi::RenderDevicePtr device;      ///< 渲染设备（最后析构）
    detail::SceneAssetSource assets;  ///< 资源读取（scene.pkg / 项目目录 / WE assets）
    SceneGraph graph;                 ///< 场景图
    QHash<const format::MdlFile*, std::shared_ptr<MeshBuffers>> meshes;  ///< 模型 → 共享网格缓冲
    QHash<QString, std::shared_ptr<TextureAsset>> textures;              ///< 纹理路径 → 资源
    // 元素含只能移动的缓冲句柄，QList 的隐式共享要求可拷贝，这里用 std::vector
    std::vector<PreparedLayer> layers;                               ///< 绘制图层
    std::vector<std::unique_ptr<ParticleRuntime>> particleRuntimes;  ///< 粒子运行时（与图层同寿命）
    QHash<qint32, rhi::ShaderProgram> programs;                      ///< 混合模式 → 着色器程序
    QHash<qint32, rhi::ShaderProgram> meshPrograms;                  ///< 混合模式 → 网格着色器程序
    QHash<qint32, rhi::ShaderProgram> particlePrograms;              ///< 混合模式 → 粒子着色器程序
    std::map<qint32, rhi::ScopedHandle<PipelineHandle>>
        particlePipelines;  ///< 粒子管线（键同 pipelines）
    std::map<qint32, rhi::ScopedHandle<PipelineHandle>>
        meshPipelines;  ///< 网格管线（键同 pipelines：blend * 8 + format）
    std::map<qint32, rhi::ScopedHandle<PipelineHandle>>
        pipelines;  ///< 混合模式 + 目标格式 → 管线（键为 blend * 8 + format，句柄只能移动）
    rhi::ScopedHandle<TargetHandle> target;    ///< 输出目标
    QSize targetSize;                          ///< 输出目标尺寸
    QList<rhi::TargetHandle> externalTargets;  ///< 外部共享纹理目标（直出路径）
    QSize externalSize;                        ///< 外部目标的帧尺寸
    QSize textureLimit;                        ///< 纹理解码上限（超过它的封装图像按比例缩小后解码）
    QSize sceneSize;                           ///< 构图尺寸
    bool animated{false};                      ///< 是否含 GIF 动画纹理
    bool effectsAnimated{false};  ///< 是否有可执行的 effect 引用 `g_Time` / `g_Frametime`
    qint64 lastFrameTimeMs{-1};   ///< 上一帧的场景时间，用于算 g_Frametime
    WeProgramCache programCache;  ///< effect 着色器改写缓存（按 combo 取值区分）
    std::map<QString, rhi::ScopedHandle<PipelineHandle>>
        effectPipelines;                             ///< 着色器缓存键 → effect 管线
    QHash<QString, QString> effectPipelineFailures;  ///< 着色器缓存键 → 管线创建失败原因
    rhi::ShaderProgram copyProgram;  ///< 图层原图拷进 effect 目标用的程序（非预乘输出）
    rhi::ScopedHandle<PipelineHandle> copyPipeline;         ///< 拷贝管线（不混合）
    std::map<EffectTargetKey, PooledTarget> effectTargets;  ///< effect 中间目标池（乒乓目标与 FBO）
    qsizetype effectTargetBytes{0};  ///< 目标池占用的字节数（上限 `kMaxEffectTargetBytes`）

    /**
     * @brief 上传一张 RGBA8 / 块压缩图像。
     * @param desc 纹理描述。
     * @param data mip 数据。
     * @param imageSize 有效图像尺寸。
     * @param options 寻址与过滤方式。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果；失败时 `texture` 无效。
     */
    UploadedImage upload(rhi::TextureDesc desc, const rhi::TextureData& data, QSize imageSize,
                         const TextureOptions& options, QString* error)
    {
        desc.address = options.address;
        desc.linearFilter = options.linearFilter;
        UploadedImage image;
        image.texture = rhi::ScopedHandle<TextureHandle>(device.get(),
                                                         device->createTexture(desc, data, error));
        image.textureSize = desc.size;
        image.imageSize = imageSize.isEmpty() ? desc.size : imageSize.boundedTo(desc.size);
        // 原始 mip 路径没有缩放：声明尺寸就是有效图像尺寸；封装图像路径会再覆盖它
        image.declaredSize = image.imageSize;
        return image;
    }

    /**
     * @brief 解码 FreeImage 封装的图像并上传（后端生成 mip）。
     * @param encoded PNG / JPEG 等字节。
     * @param options 寻址与过滤方式。
     * @param sizeLimit 解码尺寸上限（像素，按比例缩小后解码）；空表示不限制。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    UploadedImage uploadEncoded(const QByteArray& encoded, const TextureOptions& options,
                                QSize sizeLimit, QString* error)
    {
        QBuffer buffer;
        buffer.setData(encoded);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const QSize size = reader.size();
        if (size.isEmpty() || size.width() > rhi::kMaxTextureEdge ||
            size.height() > rhi::kMaxTextureEdge)
        {
            setError(
                error,
                QStringLiteral("封装图像尺寸非法：%1x%2").arg(size.width()).arg(size.height()));
            return {};
        }
        // 边长合法不代表解码后的大小可接受：一张小体积 PNG 可以声明 16384²，
        // 解码后是 1 GiB。先按声明尺寸卡住总字节数，解码后再按实际尺寸复核。
        const qint64 budget = static_cast<qint64>(format::kMaxPkgEntryBytes);
        const auto decodedBytes = [](QSize imageSize) -> qint64
        {
            return static_cast<qint64>(imageSize.width()) * imageSize.height() * 4;
        };
        if (decodedBytes(size) > budget)
        {
            setError(
                error,
                QStringLiteral("封装图像解码后过大：%1x%2").arg(size.width()).arg(size.height()));
            return {};
        }
        // 大图按上限缩小：JPEG 能按 DCT 缩放直接解出目标尺寸，解码成本随像素数下降；
        // PNG 等格式忽略该请求，解完仍是原尺寸，下面再统一缩到上限，省下纹理显存与上传量
        rhi::TextureDesc desc;
        QSize scaledSize;
        if (!sizeLimit.isEmpty())
        {
            const qreal scale = qMin(static_cast<qreal>(sizeLimit.width()) / size.width(),
                                     static_cast<qreal>(sizeLimit.height()) / size.height());
            if (scale < 1.0)
            {
                scaledSize = QSize(qMax(1, qRound(size.width() * scale)),
                                   qMax(1, qRound(size.height() * scale)));
                reader.setScaledSize(scaledSize);
            }
        }
        QImage decoded = reader.read();
        if (decoded.isNull())
        {
            setError(error, QStringLiteral("封装图像解码失败：%1").arg(reader.errorString()));
            return {};
        }
        if (!scaledSize.isEmpty() && decoded.size() != scaledSize)
        {
            decoded = decoded.scaled(scaledSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
        if (decodedBytes(decoded.size()) > budget)
        {
            setError(error, QStringLiteral("封装图像解码后过大：%1x%2")
                                .arg(decoded.width())
                                .arg(decoded.height()));
            return {};
        }
        decoded = decoded.convertToFormat(QImage::Format_RGBA8888);
        desc.size = decoded.size();
        desc.format = rhi::PixelFormat::Rgba8;
        desc.mipLevels = qMin(rhi::maxMipLevels(desc.size), rhi::kMaxMipLevels);
        desc.generateMipmaps = desc.mipLevels > 1;
        rhi::TextureData data;
        QByteArray pixels(static_cast<qsizetype>(desc.size.width()) * desc.size.height() * 4,
                          Qt::Uninitialized);
        const qsizetype rowBytes = static_cast<qsizetype>(desc.size.width()) * 4;
        for (qint32 row = 0; row < desc.size.height(); ++row)
        {
            std::memcpy(pixels.data() + row * rowBytes, decoded.constScanLine(row),
                        static_cast<size_t>(rowBytes));
        }
        data.mips.append(pixels);
        UploadedImage uploaded = upload(desc, data, desc.size, options, error);
        // 图层与构图尺寸的回退要按声明尺寸算：缩小解码不改变图层在场景里的大小
        uploaded.declaredSize = size;
        return uploaded;
    }

    /**
     * @brief 把一张原始 mip 图像转换成可上传的格式并上传。
     * @param tex 纹理文件（取格式与图像尺寸）。
     * @param mips 该图像的 mip 列表。
     * @param options 寻址、过滤与双通道展开方式。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    UploadedImage uploadRaw(const format::TexFile& tex, const QList<format::TexMip>& mips,
                            const TextureOptions& options, QString* error)
    {
        if (mips.isEmpty() || mips.constFirst().size.isEmpty())
        {
            setError(error, QStringLiteral("纹理没有 mip 数据"));
            return {};
        }
        const QSize base = mips.constFirst().size;
        rhi::PixelFormat native = rhi::PixelFormat::Rgba8;
        bool block = false;
        switch (tex.format)
        {
            case format::TexPixelFormat::Rgba8888:
                native = rhi::PixelFormat::Rgba8;
                break;
            case format::TexPixelFormat::Dxt1:
                native = rhi::PixelFormat::Bc1;
                block = true;
                break;
            case format::TexPixelFormat::Dxt3:
                native = rhi::PixelFormat::Bc2;
                block = true;
                break;
            case format::TexPixelFormat::Dxt5:
                native = rhi::PixelFormat::Bc3;
                block = true;
                break;
            case format::TexPixelFormat::R8:
            case format::TexPixelFormat::Rg88:
                native = rhi::PixelFormat::Rgba8;
                break;
            case format::TexPixelFormat::Unknown:
            default:
                setError(error, QStringLiteral("不支持的纹理像素格式：%1")
                                    .arg(static_cast<qint32>(tex.format)));
                return {};
        }
        const bool keepBlocks = block && device->supportsFormat(native);
        const rhi::PixelFormat uploadFormat = keepBlocks ? native : rhi::PixelFormat::Rgba8;

        rhi::TextureDesc desc;
        desc.size = base;
        desc.format = uploadFormat;
        rhi::TextureData data;
        // R8 / RG88 展开成 RGBA8 后是 4 倍字节：解析层的单文件上限只统计存储字节，
        // 这里按展开后的字节累计卡住整张纹理，超了就整张跳过（不让它占满 CPU 与显存）
        qint64 expandedBytes = 0;
        // 逐级转换；某一级尺寸与减半规则不符时停在上一级，避免把坏数据交给后端
        for (qsizetype level = 0; level < mips.size() && level < rhi::kMaxMipLevels; ++level)
        {
            const format::TexMip& mip = mips.at(level);
            if (mip.size != rhi::mipSize(base, static_cast<qint32>(level)))
            {
                break;
            }
            QByteArray bytes;
            if (keepBlocks)
            {
                const qint64 expected = rhi::mipByteSize(native, mip.size);
                if (mip.pixels.size() < expected)
                {
                    break;
                }
                bytes = mip.pixels.left(static_cast<qsizetype>(expected));
            }
            else if (block)
            {
                std::optional<QByteArray> decoded =
                    format::decodeBlockCompressed(tex.format, mip.size, mip.pixels, error);
                if (!decoded.has_value())
                {
                    break;
                }
                bytes = std::move(*decoded);
            }
            else
            {
                const qint32 channels = tex.format == format::TexPixelFormat::R8     ? 1
                                        : tex.format == format::TexPixelFormat::Rg88 ? 2
                                                                                     : 4;
                const qint64 expected =
                    static_cast<qint64>(mip.size.width()) * mip.size.height() * channels;
                if (mip.pixels.size() < expected)
                {
                    break;
                }
                if (channels == 4)
                {
                    bytes = mip.pixels.left(static_cast<qsizetype>(expected));
                }
                else
                {
                    const qint64 expanded =
                        static_cast<qint64>(mip.size.width()) * mip.size.height() * 4;
                    if (expandedBytes + expanded > format::kMaxPkgEntryBytes)
                    {
                        qCWarning(lcSceneRenderer).noquote()
                            << "单通道纹理展开后超过" << format::kMaxPkgEntryBytes << "字节，跳过"
                            << QStringLiteral("%1x%2").arg(base.width()).arg(base.height());
                        setError(error, QStringLiteral("纹理展开后超过 %1 字节")
                                            .arg(format::kMaxPkgEntryBytes));
                        return {};
                    }
                    expandedBytes += expanded;
                    bytes = expandToRgba(mip.pixels, mip.size, channels, options.dataChannels);
                }
            }
            data.mips.append(bytes);
        }
        if (data.mips.isEmpty())
        {
            if (error != nullptr && error->isEmpty())
            {
                *error = QStringLiteral("纹理第 0 级数据不完整");
            }
            return {};
        }
        desc.mipLevels = static_cast<qint32>(data.mips.size());
        return upload(desc, data, tex.imageSize, options, error);
    }

    /**
     * @brief 加载并上传一个纹理资源（同一路径、同一用途只上传一次）。
     * @param path 纹理资源路径。
     * @param effectInput true 时按 effect 输入上传：寻址与过滤取 TEX 标志位（未置 clampuvs 时
     *        重复寻址），RG88 按数据纹理展开；false 时按图层原图上传（钳制、线性过滤）。
     * @param error 失败原因，可为 nullptr。
     * @return 资源；读取、解析或上传失败返回空指针。
     */
    const TextureAsset* loadTexture(const QString& path, bool effectInput, QString* error)
    {
        const QString key = effectInput ? path + QStringLiteral("|effect") : path;
        const auto found = textures.constFind(key);
        if (found != textures.constEnd())
        {
            return found->get();
        }
        const std::optional<QByteArray> bytes = assets.read(path);
        if (!bytes.has_value())
        {
            setError(error, QStringLiteral("纹理缺失：%1").arg(path));
            return nullptr;
        }
        const std::optional<format::TexFile> tex = format::parseTexFile(*bytes, error);
        if (!tex.has_value())
        {
            return nullptr;
        }
        if (tex->isVideoMp4)
        {
            setError(error, QStringLiteral("视频纹理不支持：%1").arg(path));
            return nullptr;
        }
        TextureOptions options;
        if (effectInput)
        {
            options.address = (tex->flags & kTexFlagClampUvs) != 0U ? rhi::AddressMode::Clamp
                                                                    : rhi::AddressMode::Repeat;
            options.linearFilter = (tex->flags & kTexFlagNoInterpolation) == 0U;
            options.dataChannels = true;
        }
        auto asset = std::make_shared<TextureAsset>();
        // 动画纹理的帧表是原始像素坐标（见 `format::TexFrame`），帧 uv 用 `textureSize`
        // 换算：缩放解码会让帧矩形错位，这类纹理因此整尺寸解码
        const QSize limit = tex->frames.isEmpty() ? textureLimit : QSize();
        for (const format::TexImage& image : tex->images)
        {
            UploadedImage uploaded = image.encodedImage.isEmpty()
                                         ? uploadRaw(*tex, image.mips, options, error)
                                         : uploadEncoded(image.encodedImage, options, limit, error);
            if (!uploaded.texture.isValid())
            {
                return nullptr;
            }
            asset->images.push_back(std::move(uploaded));
        }
        if (asset->images.empty())
        {
            setError(error, QStringLiteral("纹理没有图像：%1").arg(path));
            return nullptr;
        }
        if (tex->isAnimated() && tex->frames.size() > 1)
        {
            asset->frames = tex->frames;
        }
        const TextureAsset* result = asset.get();
        textures.insert(key, std::move(asset));
        return result;
    }

    /**
     * @brief 取（必要时上传）一个 puppet 模型的共享网格缓冲。
     * @param model 解析好的 puppet 模型。
     * @param error 失败原因，可为 nullptr。
     * @return 共享缓冲；没有顶点 / 三角形或上传失败返回空指针（调用方退回四边形绘制）。
     * @note 顶点位置保持文件里的像素坐标（图片中心为原点、y 向上），绘制时由图层的世界变换
     *       负责缩放；因此同一模型被多个克隆图层引用时只上传一次。
     */
    const MeshBuffers* meshFor(const format::MdlFile& model, QString* error)
    {
        const auto found = meshes.constFind(&model);
        if (found != meshes.constEnd())
        {
            return found.value().get();
        }
        if (model.vertices.isEmpty() || model.triangles.isEmpty())
        {
            setError(error, QStringLiteral("puppet 模型没有顶点或三角形"));
            return nullptr;
        }
        QByteArray vertices;
        vertices.reserve(static_cast<qsizetype>(model.vertices.size()) * rhi::kSkinnedVertexBytes);
        for (const format::MdlVertex& vertex : model.vertices)
        {
            const float position[2] = {static_cast<float>(vertex.position.x()),
                                       static_cast<float>(vertex.position.y())};
            const float uv[2] = {static_cast<float>(vertex.uv.x()),
                                 static_cast<float>(vertex.uv.y())};
            vertices.append(reinterpret_cast<const char*>(position), sizeof(position));
            vertices.append(reinterpret_cast<const char*>(uv), sizeof(uv));
            const quint32 bones[4] = {
                static_cast<quint32>(vertex.bones.at(0)), static_cast<quint32>(vertex.bones.at(1)),
                static_cast<quint32>(vertex.bones.at(2)), static_cast<quint32>(vertex.bones.at(3))};
            vertices.append(reinterpret_cast<const char*>(bones), sizeof(bones));
            const float weights[4] = {
                static_cast<float>(vertex.weights.at(0)), static_cast<float>(vertex.weights.at(1)),
                static_cast<float>(vertex.weights.at(2)), static_cast<float>(vertex.weights.at(3))};
            vertices.append(reinterpret_cast<const char*>(weights), sizeof(weights));
        }
        QByteArray indices;
        indices.reserve(static_cast<qsizetype>(model.triangles.size()) * 6);
        for (const std::array<quint16, 3>& triangle : model.triangles)
        {
            indices.append(reinterpret_cast<const char*>(triangle.data()),
                           static_cast<qsizetype>(sizeof(quint16) * triangle.size()));
        }
        auto buffers = std::make_shared<MeshBuffers>();
        buffers->vertices = rhi::ScopedHandle<rhi::BufferHandle>(
            device.get(), device->createBuffer(rhi::BufferKind::Vertex, vertices,
                                               rhi::kSkinnedVertexBytes, error));
        buffers->indices = rhi::ScopedHandle<rhi::BufferHandle>(
            device.get(), device->createBuffer(rhi::BufferKind::Index, indices, 2, error));
        if (!buffers->vertices.isValid() || !buffers->indices.isValid())
        {
            // 任意一个缓冲失败就整体放弃：只留顶点缓冲会让绘制走网格路径却缺少索引
            if (error != nullptr && error->isEmpty())
            {
                *error = QStringLiteral("puppet 网格缓冲创建失败");
            }
            return nullptr;
        }
        buffers->indexCount = static_cast<qint32>(model.triangles.size() * 3);
        buffers->restInverse = puppetRestInverseWorldMatrices(model);
        const MeshBuffers* result = buffers.get();
        meshes.insert(&model, std::move(buffers));
        return result;
    }

    /**
     * @brief 取（必要时创建）某混合模式与目标格式的管线。
     * @param blend 混合模式。
     * @param format 目标像素格式（内部目标 Rgba8、共享纹理目标 Bgra8）。
     * @param error 失败原因，可为 nullptr。
     * @return 管线句柄；创建失败返回无效句柄。
     */
    PipelineHandle pipelineFor(rhi::BlendMode blend, rhi::PixelFormat format, QString* error)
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

    /**
     * @brief 取（必要时创建）网格绘制用的管线（顶点缓冲输入）。
     * @param blend 混合模式。
     * @param format 目标像素格式。
     * @param error 失败原因，可为 nullptr。
     * @return 管线句柄；创建失败返回无效句柄。
     */
    PipelineHandle pipelineForMesh(rhi::BlendMode blend, rhi::PixelFormat format, QString* error)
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

    /**
     * @brief 取粒子绘制用的管线（按混合模式与目标格式惰性创建）。
     * @param blend 混合模式。
     * @param format 目标像素格式。
     * @param error 失败原因，可为 nullptr。
     * @return 管线；失败返回无效句柄。
     */
    PipelineHandle pipelineForParticle(rhi::BlendMode blend, rhi::PixelFormat format,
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

    /**
     * @brief 建「图层原图拷进 effect 目标」用的程序与管线（惰性，只建一次）。
     * @param error 失败原因，可为 nullptr。
     * @return 已可用返回 true。
     */
    bool ensureCopyPipeline(QString* error)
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

    /**
     * @brief 取目标池里的一个目标，尺寸不符时重建。
     * @param key 目标键。
     * @param size 期望像素尺寸。
     * @param error 失败原因，可为 nullptr。
     * @return 目标；创建失败或超出目标池字节预算返回 nullptr。
     * @note 目标池整个场景共用一份字节预算（`kMaxEffectTargetBytes`）：超出时只让当前这个目标
     *       创建失败，调用方的 effect 链按基础纹理绘制，其它图层不受影响。
     */
    PooledTarget* pooledTarget(EffectTargetKey key, QSize size, QString* error)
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

    /**
     * @brief 规划一个图层的 effect 链并建好管线。
     * @param prepared 已加载纹理的图层；成功时写入 `effects`。
     * @param error 失败原因（只用于整体失败，单个 effect 失败只记日志），可为 nullptr。
     * @return 管线创建没有整体失败时返回 true。
     */
    bool prepareEffects(PreparedLayer& prepared, QString* error)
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

    /**
     * @brief 把图层原图渲染进一个 effect 目标。
     * @param asset 图层纹理资源。
     * @param key 目标键。
     * @param size 目标尺寸。
     * @param timeMs 场景时间（毫秒），GIF 纹理据此取帧。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool drawLayerInto(const TextureAsset& asset, EffectTargetKey key, QSize size, qint64 timeMs,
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

    /**
     * @brief 执行一个图层上的全部 effect，返回链的最终输出。
     * @param layerIndex 图层下标（目标池按它分槽）。
     * @param prepared 已规划 effect 的图层。
     * @param baseSize effect 目标的基础尺寸。
     * @param timeMs 场景时间（毫秒）。
     * @param out 成功时写入输出纹理与 uv。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool runEffects(qint32 layerIndex, const PreparedLayer& prepared, QSize baseSize, qint64 timeMs,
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
};
}  // namespace my_dock::wallpaper::scene
