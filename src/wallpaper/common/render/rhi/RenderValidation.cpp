/**
 * @file   RenderValidation.cpp
 * @brief  RenderValidation 实现：纹理 / 目标 / 着色器 / 绘制参数的上限校验。
 */
#include "wallpaper/common/render/rhi/RenderValidation.hpp"

namespace my_dock::wallpaper::rhi
{
namespace
{
/// 块压缩格式的块边长（像素）。
constexpr qint32 kBlockEdge = 4;

/// 四边形绘制允许的最多顶点数（一个四边形）。
constexpr qint32 kMaxDrawVertices = 6;

/// 网格绘制允许的最多索引数（2^20 个三角形）。
constexpr qint32 kMaxDrawIndices = 3 * (1 << 20);

/// 粒子绘制允许的最多顶点数（每个粒子 6 个顶点，按模拟上限 2048 留余量）。
constexpr qint32 kMaxParticleDrawVertices = 6 * 2048;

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
 * @brief 判断尺寸是否在 1..kMaxTextureEdge 内。
 * @param size 尺寸。
 * @return 合法返回 true。
 */
bool isValidEdge(QSize size)
{
    return size.width() > 0 && size.height() > 0 && size.width() <= kMaxTextureEdge &&
           size.height() <= kMaxTextureEdge;
}

/**
 * @brief 每像素字节数（非块压缩格式）。
 * @param format 像素格式。
 * @return 字节数。
 */
qint64 bytesPerPixel(PixelFormat format)
{
    switch (format)
    {
        case PixelFormat::R8:
            return 1;
        case PixelFormat::Rg8:
            return 2;
        case PixelFormat::Rgba8:
        default:
            return 4;
    }
}
}  // namespace

bool isBlockCompressed(PixelFormat format)
{
    return format == PixelFormat::Bc1 || format == PixelFormat::Bc2 || format == PixelFormat::Bc3;
}

qint64 mipByteSize(PixelFormat format, QSize size)
{
    const qint64 width = qMax(1, size.width());
    const qint64 height = qMax(1, size.height());
    if (isBlockCompressed(format))
    {
        const qint64 blocksX = (width + kBlockEdge - 1) / kBlockEdge;
        const qint64 blocksY = (height + kBlockEdge - 1) / kBlockEdge;
        const qint64 blockBytes = format == PixelFormat::Bc1 ? 8 : 16;
        return blocksX * blocksY * blockBytes;
    }
    return width * height * bytesPerPixel(format);
}

QSize mipSize(QSize base, qint32 level)
{
    const qint32 shift = qBound(0, level, 30);
    return QSize(qMax(1, base.width() >> shift), qMax(1, base.height() >> shift));
}

qint32 maxMipLevels(QSize size)
{
    qint32 edge = qMax(size.width(), size.height());
    qint32 levels = 1;
    while (edge > 1)
    {
        edge >>= 1;
        ++levels;
    }
    return levels;
}

bool validateTexture(const TextureDesc& desc, const TextureData& data, QString* error)
{
    if (!isValidEdge(desc.size))
    {
        setError(
            error,
            QStringLiteral("纹理尺寸非法：%1x%2").arg(desc.size.width()).arg(desc.size.height()));
        return false;
    }
    // 尺寸已限在 kMaxTextureEdge（16384）内，边长最多 15 级，因此 kMaxMipLevels（16）这一条
    // 只是常量兜底；真正决定级数上限的是随后的 maxMipLevels(desc.size)。两条都保留：
    // 前者让文档里的常量真的被校验，后者才是当前的生效约束（尺寸上限变大时这里仍然安全）。
    if (desc.mipLevels < 1 || desc.mipLevels > kMaxMipLevels ||
        desc.mipLevels > maxMipLevels(desc.size))
    {
        setError(error, QStringLiteral("纹理 mip 级数非法：%1").arg(desc.mipLevels));
        return false;
    }
    if (desc.generateMipmaps && desc.format != PixelFormat::Rgba8)
    {
        setError(error, QStringLiteral("只有 Rgba8 纹理可以由后端生成 mip"));
        return false;
    }
    const qsizetype expectedLevels = desc.generateMipmaps ? 1 : desc.mipLevels;
    if (data.mips.size() != expectedLevels)
    {
        setError(error, QStringLiteral("纹理数据级数 %1 与描述 %2 不符")
                            .arg(data.mips.size())
                            .arg(expectedLevels));
        return false;
    }
    for (qsizetype level = 0; level < data.mips.size(); ++level)
    {
        const qint64 expected =
            mipByteSize(desc.format, mipSize(desc.size, static_cast<qint32>(level)));
        if (static_cast<qint64>(data.mips.at(level).size()) != expected)
        {
            setError(error, QStringLiteral("纹理第 %1 级数据 %2 字节，应为 %3 字节")
                                .arg(level)
                                .arg(data.mips.at(level).size())
                                .arg(expected));
            return false;
        }
    }
    return true;
}

bool validateRenderTarget(QSize size, PixelFormat format, QString* error)
{
    if (!isValidEdge(size))
    {
        setError(error,
                 QStringLiteral("渲染目标尺寸非法：%1x%2").arg(size.width()).arg(size.height()));
        return false;
    }
    if (format != PixelFormat::Rgba8 && format != PixelFormat::Bgra8)
    {
        setError(error, QStringLiteral("渲染目标只支持 Rgba8 / Bgra8"));
        return false;
    }
    return true;
}

bool validateProgram(const ShaderProgram& program, QString* error)
{
    if (program.vertexGlsl.isEmpty() || program.fragmentGlsl.isEmpty())
    {
        setError(error, QStringLiteral("着色器源码为空"));
        return false;
    }
    if (program.uniformBlockBytes < 0 || program.uniformBlockBytes > kMaxUniformBytes)
    {
        setError(error, QStringLiteral("uniform 块大小非法：%1").arg(program.uniformBlockBytes));
        return false;
    }
    for (const UniformMember& member : program.uniforms)
    {
        if (member.offset < 0 || member.size <= 0 ||
            qint64{member.offset} + member.size > program.uniformBlockBytes)
        {
            setError(error, QStringLiteral("uniform 成员越出块：%1").arg(member.name));
            return false;
        }
    }
    if (program.textureSlotCount < 0 || program.textureSlotCount > kMaxTextureSlots)
    {
        setError(error, QStringLiteral("纹理槽数非法：%1").arg(program.textureSlotCount));
        return false;
    }
    return true;
}

bool validateDrawCall(const DrawCall& call, qint32 uniformBlockBytes, QString* error)
{
    if (call.uniformData.size() != uniformBlockBytes)
    {
        setError(error, QStringLiteral("uniform 数据 %1 字节，管线要求 %2 字节")
                            .arg(call.uniformData.size())
                            .arg(uniformBlockBytes));
        return false;
    }
    if (call.vertexBuffer.isValid() && call.indexBuffer.isValid() && call.indexCount == 0)
    {
        setError(error, QStringLiteral("网格绘制给了索引缓冲但索引数为 0"));
        return false;
    }
    if (call.vertexBuffer.isValid() && call.indexCount == 0)
    {
        // 粒子绘制：每个粒子 6 个顶点（两个三角形），顶点总数由顶点缓冲决定
        if (call.vertexCount < 6 || call.vertexCount % 6 != 0 ||
            call.vertexCount > kMaxParticleDrawVertices)
        {
            setError(error, QStringLiteral("粒子顶点数非法：%1").arg(call.vertexCount));
            return false;
        }
        return true;
    }
    if (call.vertexBuffer.isValid())
    {
        // 网格绘制：按索引数校验，顶点数由顶点缓冲自己决定
        if (!call.indexBuffer.isValid())
        {
            setError(error, QStringLiteral("网格绘制缺少索引缓冲"));
            return false;
        }
        if (call.indexCount < 3 || call.indexCount % 3 != 0 || call.indexCount > kMaxDrawIndices)
        {
            setError(error, QStringLiteral("索引数非法：%1").arg(call.indexCount));
            return false;
        }
        return true;
    }
    if (call.vertexCount < 1 || call.vertexCount > kMaxDrawVertices)
    {
        setError(error, QStringLiteral("顶点数非法：%1").arg(call.vertexCount));
        return false;
    }
    return true;
}
}  // namespace my_dock::wallpaper::rhi
