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
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QList>
#include <QLoggingCategory>
#include <QRectF>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

#include <QMatrix4x4>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/PkgArchive.hpp"
#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/format/TexFile.hpp"
#include "wallpaper/scene/SceneGraph.hpp"
#include "wallpaper/scene/SceneRenderer.hpp"
#include "wallpaper/scene/ShaderSource.hpp"
#include "wallpaper/scene/rhi/RenderDevice.hpp"
#include "wallpaper/scene/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/scene/rhi/RenderValidation.hpp"
#include "wallpaper/source/WallpaperProject.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcSceneRenderer, "mydock.wallpaper.scene")

using rhi::PipelineHandle;
using rhi::TargetHandle;
using rhi::TextureHandle;

/// 场景主文件的默认名（project.json 缺失或未给出 `file` 时使用）。
const QString kDefaultSceneFile = QStringLiteral("scene.json");

/**
 * @brief 写入失败原因。
 * @param error 输出位置，可为 nullptr。
 * @param message 原因。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 在根目录内解析一个相对路径。
 * @param root 根目录（绝对路径）；空串表示没有该根。
 * @param relative 资源引用的相对路径（来自不可信的场景文件）。
 * @return 绝对路径；根为空、引用为绝对路径或规范化后越出根目录时返回空串。
 */
QString resolveInside(const QString& root, const QString& relative)
{
    if (root.isEmpty() || relative.isEmpty() || QDir::isAbsolutePath(relative) ||
        relative.contains(QLatin1Char(':')))
    {
        return {};
    }
    const QString base = QDir::cleanPath(QDir(root).absolutePath());
    const QString joined = QDir::cleanPath(base + QLatin1Char('/') + relative);
    if (!joined.startsWith(base + QLatin1Char('/'), Qt::CaseInsensitive))
    {
        return {};
    }
    return joined;
}

/**
 * @brief 读一个文件（带大小上限）。
 * @param path 绝对路径。
 * @return 内容；不存在、不是普通文件、超过 `kMaxPkgEntryBytes` 或读失败返回 nullopt。
 */
std::optional<QByteArray> readLimitedFile(const QString& path)
{
    const QFileInfo info(path);
    if (path.isEmpty() || !info.isFile() || info.size() > format::kMaxPkgEntryBytes)
    {
        return std::nullopt;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::nullopt;
    }
    QByteArray bytes = file.readAll();
    if (bytes.size() != info.size())
    {
        return std::nullopt;
    }
    return bytes;
}

/**
 * @brief 把单通道 / 双通道像素展开成 RGBA8。
 * @param pixels 源像素（紧密排列）。
 * @param size 像素尺寸。
 * @param channels 每像素通道数（1 或 2）。
 * @return RGBA8；1 通道为 (r, r, r, 255)，2 通道为 (r, r, r, g)。
 */
QByteArray expandToRgba(const QByteArray& pixels, QSize size, qint32 channels)
{
    const qsizetype count = static_cast<qsizetype>(size.width()) * size.height();
    QByteArray out(count * 4, Qt::Uninitialized);
    const auto* src = reinterpret_cast<const uchar*>(pixels.constData());
    auto* dst = reinterpret_cast<uchar*>(out.data());
    for (qsizetype index = 0; index < count; ++index)
    {
        const uchar value = src[index * channels];
        dst[index * 4 + 0] = value;
        dst[index * 4 + 1] = value;
        dst[index * 4 + 2] = value;
        dst[index * 4 + 3] = channels == 2 ? src[index * channels + 1] : uchar{255};
    }
    return out;
}

/**
 * @brief 一张上传好的纹理图像及其在纹理里的有效区域。
 */
struct UploadedImage
{
    rhi::ScopedHandle<TextureHandle> texture;  ///< 纹理
    QSize textureSize;                         ///< 纹理第 0 级像素尺寸
    QSize imageSize;                           ///< 有效图像尺寸（不含补齐）
};

/**
 * @brief 一个纹理资源：一张或多张图像，GIF 纹理另带帧表。
 */
struct TextureAsset
{
    std::vector<UploadedImage> images;  ///< 图像（下标即 `TexFrame::imageId`）
    QList<format::TexFrame> frames;     ///< GIF 帧表；静态纹理为空
};

/**
 * @brief 准备好的一个绘制图层。
 */
struct PreparedLayer
{
    SceneLayer layer;                    ///< 场景图层
    const TextureAsset* asset{nullptr};  ///< 纹理资源（属于 `Impl::textures`）
};
}  // namespace

/**
 * @brief SceneRenderer 的内部状态。
 * @note 成员按声明逆序析构：句柄先于设备释放。
 */
struct SceneRenderer::Impl
{
    rhi::RenderDevicePtr device;                             ///< 渲染设备（最后析构）
    std::unique_ptr<format::PkgArchive> archive;             ///< scene.pkg；松散目录为空
    SceneSource source;                                      ///< 场景来源
    SceneGraph graph;                                        ///< 场景图
    QHash<QString, std::shared_ptr<TextureAsset>> textures;  ///< 纹理路径 → 资源
    QList<PreparedLayer> layers;                             ///< 绘制图层
    QHash<qint32, rhi::ShaderProgram> programs;              ///< 混合模式 → 着色器程序
    std::map<qint32, rhi::ScopedHandle<PipelineHandle>>
        pipelines;                           ///< 混合模式 → 管线（句柄只能移动）
    rhi::ScopedHandle<TargetHandle> target;  ///< 输出目标
    QSize targetSize;                        ///< 输出目标尺寸
    QSize sceneSize;                         ///< 构图尺寸
    bool animated{false};                    ///< 是否含 GIF 动画纹理

    /**
     * @brief 按「scene.pkg → 项目目录 → WE assets」读一个资源。
     * @param path 资源相对路径。
     * @return 内容；都找不到返回 nullopt。
     */
    std::optional<QByteArray> readAsset(const QString& path) const
    {
        if (path.isEmpty())
        {
            return std::nullopt;
        }
        if (archive)
        {
            if (archive->find(path).has_value())
            {
                QString error;
                std::optional<QByteArray> bytes = archive->read(path, &error);
                if (bytes.has_value())
                {
                    return bytes;
                }
                qCWarning(lcSceneRenderer).noquote() << "读包内资源失败" << path << error;
            }
        }
        if (std::optional<QByteArray> bytes =
                readLimitedFile(resolveInside(source.projectDir, path)))
        {
            return bytes;
        }
        return readLimitedFile(resolveInside(source.weAssetsDir, path));
    }

    /**
     * @brief 上传一张 RGBA8 / 块压缩图像。
     * @param desc 纹理描述。
     * @param data mip 数据。
     * @param imageSize 有效图像尺寸。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果；失败时 `texture` 无效。
     */
    UploadedImage upload(const rhi::TextureDesc& desc, const rhi::TextureData& data,
                         QSize imageSize, QString* error)
    {
        UploadedImage image;
        image.texture = rhi::ScopedHandle<TextureHandle>(device.get(),
                                                         device->createTexture(desc, data, error));
        image.textureSize = desc.size;
        image.imageSize = imageSize.isEmpty() ? desc.size : imageSize.boundedTo(desc.size);
        return image;
    }

    /**
     * @brief 解码 FreeImage 封装的图像并上传（后端生成 mip）。
     * @param encoded PNG / JPEG 等字节。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    UploadedImage uploadEncoded(const QByteArray& encoded, QString* error)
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
        QImage decoded = reader.read();
        if (decoded.isNull())
        {
            setError(error, QStringLiteral("封装图像解码失败：%1").arg(reader.errorString()));
            return {};
        }
        decoded = decoded.convertToFormat(QImage::Format_RGBA8888);
        rhi::TextureDesc desc;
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
        return upload(desc, data, desc.size, error);
    }

    /**
     * @brief 把一张原始 mip 图像转换成可上传的格式并上传。
     * @param tex 纹理文件（取格式与图像尺寸）。
     * @param mips 该图像的 mip 列表。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    UploadedImage uploadRaw(const format::TexFile& tex, const QList<format::TexMip>& mips,
                            QString* error)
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
                bytes = channels == 4 ? mip.pixels.left(static_cast<qsizetype>(expected))
                                      : expandToRgba(mip.pixels, mip.size, channels);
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
        return upload(desc, data, tex.imageSize, error);
    }

    /**
     * @brief 加载并上传一个纹理资源（同一路径只上传一次）。
     * @param path 纹理资源路径。
     * @param error 失败原因，可为 nullptr。
     * @return 资源；读取、解析或上传失败返回空指针。
     */
    const TextureAsset* loadTexture(const QString& path, QString* error)
    {
        const auto found = textures.constFind(path);
        if (found != textures.constEnd())
        {
            return found->get();
        }
        const std::optional<QByteArray> bytes = readAsset(path);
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
        auto asset = std::make_shared<TextureAsset>();
        for (const format::TexImage& image : tex->images)
        {
            UploadedImage uploaded = image.encodedImage.isEmpty()
                                         ? uploadRaw(*tex, image.mips, error)
                                         : uploadEncoded(image.encodedImage, error);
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
        textures.insert(path, std::move(asset));
        return result;
    }

    /**
     * @brief 取（必要时创建）某混合模式的管线。
     * @param blend 混合模式。
     * @param error 失败原因，可为 nullptr。
     * @return 管线句柄；创建失败返回无效句柄。
     */
    PipelineHandle pipelineFor(rhi::BlendMode blend, QString* error)
    {
        const qint32 key = static_cast<qint32>(blend);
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
        const PipelineHandle handle = device->createPipeline(desc, program, error);
        if (!handle.isValid())
        {
            return {};
        }
        programs.insert(key, program);
        pipelines.emplace(key, rhi::ScopedHandle<PipelineHandle>(device.get(), handle));
        return handle;
    }
};

namespace
{
/**
 * @brief 按名字把 float 数组写进 uniform 块。
 * @param program 着色器程序（反射信息）。
 * @param name 成员名。
 * @param values 数据。
 * @param count float 个数。
 * @param block uniform 块。
 */
void writeUniform(const rhi::ShaderProgram& program, const QString& name, const float* values,
                  qint32 count, QByteArray* block)
{
    for (const rhi::UniformMember& member : program.uniforms)
    {
        const qint32 bytes = count * static_cast<qint32>(sizeof(float));
        if (member.name == name && member.size >= bytes && member.offset + bytes <= block->size())
        {
            std::memcpy(block->data() + member.offset, values, static_cast<size_t>(bytes));
            return;
        }
    }
}
}  // namespace

SceneRenderer::SceneRenderer() = default;

SceneRenderer::~SceneRenderer() = default;

SceneRenderer::SceneRenderer(SceneRenderer&& other) noexcept = default;

SceneRenderer& SceneRenderer::operator=(SceneRenderer&& other) noexcept = default;

bool SceneRenderer::open(const SceneSource& source, RenderBackendPreference preference,
                         QString* error)
{
    close();
    auto impl = std::make_unique<Impl>();
    impl->source = source;

    if (!source.pkgPath.isEmpty())
    {
        impl->archive = format::PkgArchive::open(source.pkgPath, error);
        if (!impl->archive)
        {
            return false;
        }
    }
    else if (source.projectDir.isEmpty())
    {
        setError(error, QStringLiteral("场景来源既没有 scene.pkg 也没有项目目录"));
        return false;
    }

    // 场景主文件名取 project.json 的 file；缺失或不是 json 时用 scene.json
    QString sceneFile = kDefaultSceneFile;
    if (const std::optional<QByteArray> projectBytes =
            readLimitedFile(resolveInside(source.projectDir, QStringLiteral("project.json"))))
    {
        const std::optional<wallpaper::source::WallpaperProject> project =
            wallpaper::source::parseWallpaperProject(*projectBytes, nullptr);
        if (project.has_value() &&
            project->file.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive))
        {
            sceneFile = project->file;
        }
    }
    std::optional<QByteArray> sceneBytes = impl->readAsset(sceneFile);
    if (!sceneBytes.has_value() && sceneFile != kDefaultSceneFile)
    {
        sceneBytes = impl->readAsset(kDefaultSceneFile);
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
                                      return reader->readAsset(path);
                                  });
    if (impl->graph.layers.isEmpty())
    {
        setError(error, QStringLiteral("场景没有可渲染的图层"));
        return false;
    }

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
        const TextureAsset* asset = impl->loadTexture(layer.texturePath, &textureError);
        if (asset == nullptr)
        {
            qCWarning(lcSceneRenderer).noquote()
                << "跳过图层" << layer.objectId << layer.name << "：" << textureError;
            continue;
        }
        if (!impl->pipelineFor(layer.blend, &textureError).isValid())
        {
            setError(error, QStringLiteral("图层管线创建失败：%1").arg(textureError));
            return false;
        }
        PreparedLayer prepared;
        prepared.layer = layer;
        prepared.asset = asset;
        if (prepared.layer.size.isEmpty())
        {
            prepared.layer.size = QSizeF(asset->images.front().imageSize);
        }
        impl->animated = impl->animated || !asset->frames.isEmpty();
        impl->layers.append(prepared);
    }
    if (impl->layers.isEmpty())
    {
        setError(error, QStringLiteral("场景的图层纹理全部无法加载"));
        return false;
    }

    impl->sceneSize = impl->graph.sceneSize;
    if (impl->sceneSize.isEmpty())
    {
        impl->sceneSize = impl->layers.constFirst().layer.size.toSize();
    }
    if (impl->sceneSize.isEmpty())
    {
        setError(error, QStringLiteral("无法确定场景构图尺寸"));
        return false;
    }
    qCInfo(lcSceneRenderer).noquote()
        << "场景已打开：" << impl->layers.size() << "个图层，跳过" << impl->graph.skipped.size()
        << "个对象，构图" << impl->sceneSize << "，后端" << impl->device->description();
    m_impl = std::move(impl);
    return true;
}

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

    const QColor clear = impl.graph.clearEnabled ? impl.graph.clearColor : QColor(Qt::black);
    if (!device.beginPass(impl.target.get(), clear))
    {
        setError(error, QStringLiteral("开始渲染 pass 失败"));
        return std::nullopt;
    }
    const QMatrix4x4 projection = coverProjection(QSizeF(impl.sceneSize), targetSize);
    for (const PreparedLayer& prepared : std::as_const(impl.layers))
    {
        const SceneLayer& layer = prepared.layer;
        const TextureAsset& asset = *prepared.asset;
        const qint32 key = static_cast<qint32>(layer.blend);
        const rhi::ShaderProgram& program = impl.programs[key];

        // 静态纹理取有效区域；GIF 取当前帧的子矩形
        const UploadedImage* image = &asset.images.front();
        QRectF uv(0.0, 0.0,
                  static_cast<qreal>(image->imageSize.width()) / image->textureSize.width(),
                  static_cast<qreal>(image->imageSize.height()) / image->textureSize.height());
        const qsizetype frameIndex = animationFrameIndex(asset.frames, timeMs);
        if (frameIndex >= 0)
        {
            const format::TexFrame& frame = asset.frames.at(frameIndex);
            if (frame.imageId >= 0 && static_cast<size_t>(frame.imageId) < asset.images.size())
            {
                image = &asset.images.at(static_cast<size_t>(frame.imageId));
                const qreal width = image->textureSize.width();
                const qreal height = image->textureSize.height();
                uv = QRectF(frame.x / width, frame.y / height, frame.width / width,
                            frame.height / height);
            }
        }

        QMatrix4x4 mvp = projection * layer.transform;
        mvp.scale(static_cast<float>(layer.size.width()), static_cast<float>(layer.size.height()),
                  1.0F);
        const std::array<float, 4> color{
            static_cast<float>(layer.color.redF()), static_cast<float>(layer.color.greenF()),
            static_cast<float>(layer.color.blueF()), static_cast<float>(layer.alpha)};
        const std::array<float, 4> uvRect{static_cast<float>(uv.x()), static_cast<float>(uv.y()),
                                          static_cast<float>(uv.width()),
                                          static_cast<float>(uv.height())};

        rhi::DrawCall call;
        call.pipeline = impl.pipelines.at(key).get();
        call.textures[0] = image->texture.get();
        call.uniformData = QByteArray(program.uniformBlockBytes, '\0');
        // QMatrix4x4 按列主序存放，与 GLSL std140 的 mat4 默认布局一致
        writeUniform(program, QStringLiteral("g_ModelViewProjectionMatrix"), mvp.constData(), 16,
                     &call.uniformData);
        writeUniform(program, QStringLiteral("g_Color"), color.data(), 4, &call.uniformData);
        writeUniform(program, QStringLiteral("g_UvRect"), uvRect.data(), 4, &call.uniformData);
        device.draw(call);
    }
    device.endPass();

    QImage frame;
    if (!device.readback(impl.target.get(), &frame, error))
    {
        return std::nullopt;
    }
    return frame.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}
}  // namespace my_dock::wallpaper::scene
