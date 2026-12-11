/**
 * @file   SceneRendererUpload.cpp
 * @brief  SceneRenderer::Impl 的实现（纹理与网格）。
 */
#include "wallpaper/scene/SceneRendererImpl.hpp"

namespace my_dock::wallpaper::scene
{

    UploadedImage SceneRenderer::Impl::upload(rhi::TextureDesc desc, const rhi::TextureData& data, QSize imageSize,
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

    UploadedImage SceneRenderer::Impl::uploadEncoded(const QByteArray& encoded, const TextureOptions& options,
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

    UploadedImage SceneRenderer::Impl::uploadRaw(const format::TexFile& tex, const QList<format::TexMip>& mips,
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

    const TextureAsset* SceneRenderer::Impl::loadTexture(const QString& path, bool effectInput, QString* error)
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

    const MeshBuffers* SceneRenderer::Impl::meshFor(const format::MdlFile& model, QString* error)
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
}  // namespace my_dock::wallpaper::scene
