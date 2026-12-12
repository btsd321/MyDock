/**
 * @file   SceneTextureUploader.cpp
 * @brief  纹理上传的实现：原始 mip、块压缩与 FreeImage 封装三条路径。
 */
#include <QBuffer>
#include <QImage>
#include <QImageReader>

#include "wallpaper/scene/SceneTextureUploader.hpp"

namespace my_dock::wallpaper::scene
{
using namespace detail;

/**
 * @brief 构造。
 * @param m_device 渲染设备的持有指针（非拥有）。
 */
SceneTextureUploader::SceneTextureUploader(const rhi::RenderDevicePtr& device)
    : m_device(device)
{
}

UploadedImage SceneTextureUploader::upload(rhi::TextureDesc desc, const rhi::TextureData& data,
                                           QSize imageSize, const TextureOptions& options,
                                           QString* error)
{
    desc.address = options.address;
    desc.linearFilter = options.linearFilter;
    UploadedImage image;
    image.texture = rhi::ScopedHandle<TextureHandle>(m_device.get(),
                                                     m_device->createTexture(desc, data, error));
    image.textureSize = desc.size;
    image.imageSize = imageSize.isEmpty() ? desc.size : imageSize.boundedTo(desc.size);
    // 原始 mip 路径没有缩放：声明尺寸就是有效图像尺寸；封装图像路径会再覆盖它
    image.declaredSize = image.imageSize;
    return image;
}

UploadedImage SceneTextureUploader::uploadEncoded(const QByteArray& encoded,
                                                  const TextureOptions& options, QSize sizeLimit,
                                                  QString* error)
{
    QBuffer buffer;
    buffer.setData(encoded);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const QSize size = reader.size();
    if (size.isEmpty() || size.width() > rhi::kMaxTextureEdge ||
        size.height() > rhi::kMaxTextureEdge)
    {
        setError(error,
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
        setError(error,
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
        setError(
            error,
            QStringLiteral("封装图像解码后过大：%1x%2").arg(decoded.width()).arg(decoded.height()));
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

UploadedImage SceneTextureUploader::uploadRaw(const format::TexFile& tex,
                                              const QList<format::TexMip>& mips,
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
            setError(
                error,
                QStringLiteral("不支持的纹理像素格式：%1").arg(static_cast<qint32>(tex.format)));
            return {};
    }
    const bool keepBlocks = block && m_device->supportsFormat(native);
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
                    setError(
                        error,
                        QStringLiteral("纹理展开后超过 %1 字节").arg(format::kMaxPkgEntryBytes));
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
}  // namespace my_dock::wallpaper::scene
