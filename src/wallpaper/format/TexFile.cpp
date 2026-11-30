/**
 * @file   TexFile.cpp
 * @brief  `.tex` 纹理解析实现：TEXV / TEXI / TEXB / TEXS 头、mip 读取与 LZ4 解压。
 *
 * @details
 * 布局（交叉参考 RePKG 与 dsh-wallpaper-engine，均为 MIT）：
 * - `TEXV0005` → `TEXI0001`：格式、标志、纹理宽高、图像宽高、一个未知 int32；
 * - `TEXB000x`：图像数；0003 / 0004 带 FreeImage 格式，0004 还带视频标志，只有
 *   「FreeImage 未知 + 视频标志」才使用 0004 的 mip 布局，其余按 0003 处理；
 * - 每张图像：mip 数；每级 mip：（0004 视频布局先有两个 int32、一段 NUL 结尾 json、一个 int32）
 *   宽、高，0002+ 有 LZ4 标志与解压后字节数，然后是数据长度与数据；
 * - 标志位 bit2（GIF）时末尾有 `TEXS000x` 帧表。
 *
 * @note
 * - FreeImage 封装（PNG / JPEG）的纹理只交出第 0 级 mip 的编码字节（`encodedImage`），
 *   其余级别由使用方按需重新生成；
 * - 未压缩与块压缩格式的 mip 数据必须不少于宽高推算出的字节数，否则判定损坏；
 * - 一个 tex 解出的像素总量受 `kMaxTexTotalBytes` 限制，防止多级 LZ4 叠加放大分配。
 */

#include <QByteArray>
#include <QByteArrayView>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <QtNumeric>
#include <array>
#include <utility>

#include "wallpaper/format/ByteReader.hpp"
#include "wallpaper/format/FormatError.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/Lz4Block.hpp"
#include "wallpaper/format/TexFile.hpp"

namespace my_dock::wallpaper::format
{
namespace
{
using detail::setFormatError;

/// magic 的字符数（不含 NUL），如 `TEXB0003`。
constexpr qsizetype kTexMagicChars = 8;

/// magic 的固定前缀长度（`TEXB` 等）。
constexpr qsizetype kTexMagicPrefixChars = 4;

/// FreeImage 的「未知格式」取值：mip 数据是原始像素。
constexpr qint32 kFreeImageUnknown = -1;

/// 一个 tex 解出的像素数据总上限（所有图像、所有 mip 之和）。
constexpr qint64 kMaxTexTotalBytes = kMaxPkgEntryBytes;

/// TEXB0004 视频布局里 mip 前缀 json 的最大字节数（编辑器元数据，正常只有几十字节）。
constexpr qsizetype kMaxTexConditionBytes = 1024 * 1024;

/// TEXS 每帧记录的字节数：imageId + 帧时长 + 6 个坐标分量，各 4 字节。
constexpr qint64 kTexsFrameBytes = 32;

/// 块压缩每块覆盖的边长（像素）。
constexpr qint32 kBlockEdge = 4;

/// BC1 每块字节数。
constexpr qint64 kBc1BlockBytes = 8;

/// BC2 / BC3 每块字节数。
constexpr qint64 kBc23BlockBytes = 16;

/// RGBA8 每像素字节数。
constexpr qint64 kRgbaBytes = 4;

/**
 * @brief 解析过程的共享状态。
 */
struct TexParseState
{
    ByteReader& reader;                         ///< 字节读取器
    QString* error;                             ///< 失败原因，可为 nullptr
    qint32 layoutVersion{1};                    ///< mip 布局版本（1..4）
    qint32 freeImageFormat{kFreeImageUnknown};  ///< FreeImage 格式
    qint64 totalBytes{0};                       ///< 已解出的像素字节数
};

/**
 * @brief 读一个 NUL 结尾的 magic，并要求形如「前缀 + 4 位数字」。
 * @param reader 读取器。
 * @param prefix 期望前缀（如 `TEXB`）。
 * @return 末位数字（版本号）；magic 不对或越界返回 -1。
 */
qint32 readVersionedMagic(ByteReader& reader, QByteArrayView prefix)
{
    const QByteArray magic = reader.cString(kMaxTexMagicBytes);
    if (!reader.ok() || magic.size() != kTexMagicChars || !magic.startsWith(prefix))
    {
        return -1;
    }
    qint32 version = 0;
    for (qsizetype index = kTexMagicPrefixChars; index < kTexMagicChars; ++index)
    {
        const char digit = magic.at(index);
        if (digit < '0' || digit > '9')
        {
            return -1;
        }
        version = version * 10 + (digit - '0');
    }
    return version;
}

/**
 * @brief 把 TEXI 的格式字段映射成枚举。
 * @param raw 格式原值。
 * @return 枚举；未建模的值归到 `Unknown`。
 */
TexPixelFormat toPixelFormat(qint32 raw)
{
    switch (raw)
    {
        case 0:
            return TexPixelFormat::Rgba8888;
        case 4:
            return TexPixelFormat::Dxt5;
        case 6:
            return TexPixelFormat::Dxt3;
        case 7:
            return TexPixelFormat::Dxt1;
        case 8:
            return TexPixelFormat::Rg88;
        case 9:
            return TexPixelFormat::R8;
        default:
            return TexPixelFormat::Unknown;
    }
}

/**
 * @brief 按格式与尺寸推算一级 mip 的最少字节数。
 * @param format 像素格式。
 * @param size 像素尺寸（已校验为正且不超过边长上限）。
 * @return 字节数；`Unknown` 返回 -1（不校验）。
 */
qint64 expectedPixelBytes(TexPixelFormat format, QSize size)
{
    const qint64 width = size.width();
    const qint64 height = size.height();
    const qint64 blocks =
        ((width + kBlockEdge - 1) / kBlockEdge) * ((height + kBlockEdge - 1) / kBlockEdge);
    switch (format)
    {
        case TexPixelFormat::Rgba8888:
            return width * height * kRgbaBytes;
        case TexPixelFormat::Rg88:
            return width * height * 2;
        case TexPixelFormat::R8:
            return width * height;
        case TexPixelFormat::Dxt1:
            return blocks * kBc1BlockBytes;
        case TexPixelFormat::Dxt3:
        case TexPixelFormat::Dxt5:
            return blocks * kBc23BlockBytes;
        case TexPixelFormat::Unknown:
            break;
    }
    return -1;
}

/**
 * @brief 判断边长是否在 [1, kMaxTexEdge] 内。
 * @param width 宽。
 * @param height 高。
 * @return 合法返回 true。
 */
bool isValidEdge(qint32 width, qint32 height)
{
    return width > 0 && height > 0 && width <= kMaxTexEdge && height <= kMaxTexEdge;
}

/**
 * @brief 读 TEXV / TEXI 头。
 * @param state 解析状态。
 * @param tex 输出纹理（版本、格式、标志与尺寸）。
 * @return 成功返回 true。
 */
bool readTexHeader(TexParseState& state, TexFile& tex)
{
    ByteReader& reader = state.reader;
    const qint32 containerVersion = readVersionedMagic(reader, "TEXV");
    if (containerVersion != 5)
    {
        setFormatError(state.error, QStringLiteral("不是受支持的 TEX 文件（需要 TEXV0005）"));
        return false;
    }
    tex.containerVersion = QStringLiteral("TEXV0005");
    if (readVersionedMagic(reader, "TEXI") != 1)
    {
        setFormatError(state.error, QStringLiteral("TEX 缺少 TEXI0001 头"));
        return false;
    }
    const qint32 rawFormat = reader.i32();
    tex.flags = reader.u32();
    const qint32 textureWidth = reader.i32();
    const qint32 textureHeight = reader.i32();
    const qint32 imageWidth = reader.i32();
    const qint32 imageHeight = reader.i32();
    reader.u32();  // 未知字段，各实现都不使用
    if (!reader.ok())
    {
        setFormatError(state.error, QStringLiteral("TEX 头被截断"));
        return false;
    }
    // 尺寸允许为 0（个别文件不填），但不能为负或超过边长上限
    const auto edgeOk = [](qint32 value)
    {
        return value >= 0 && value <= kMaxTexEdge;
    };
    if (!edgeOk(textureWidth) || !edgeOk(textureHeight) || !edgeOk(imageWidth) ||
        !edgeOk(imageHeight))
    {
        setFormatError(state.error, QStringLiteral("TEX 尺寸越界：%1x%2 / %3x%4")
                                        .arg(textureWidth)
                                        .arg(textureHeight)
                                        .arg(imageWidth)
                                        .arg(imageHeight));
        return false;
    }
    tex.format = toPixelFormat(rawFormat);
    tex.textureSize = QSize(textureWidth, textureHeight);
    tex.imageSize = QSize(imageWidth, imageHeight);
    return true;
}

/**
 * @brief 读 TEXB 头（版本、图像数、FreeImage 格式与视频标志）。
 * @param state 解析状态；写入 mip 布局版本与 FreeImage 格式。
 * @param tex 输出纹理（容器版本与视频标志）。
 * @param imageCount 输出图像数。
 * @return 成功返回 true。
 */
bool readImageContainerHeader(TexParseState& state, TexFile& tex, qint32* imageCount)
{
    ByteReader& reader = state.reader;
    const qint32 version = readVersionedMagic(reader, "TEXB");
    if (version < 1 || version > 4)
    {
        setFormatError(state.error, QStringLiteral("TEX 的 TEXB 头缺失或版本不受支持"));
        return false;
    }
    tex.imageContainerVersion = QStringLiteral("TEXB%1").arg(version, 4, 10, QLatin1Char('0'));
    *imageCount = reader.i32();
    state.layoutVersion = version;
    if (version >= 3)
    {
        state.freeImageFormat = reader.i32();
    }
    if (version == 4)
    {
        const bool videoFlag = reader.i32() == 1;
        tex.isVideoMp4 = videoFlag && state.freeImageFormat == kFreeImageUnknown;
        // 只有「未知格式 + 视频标志」沿用 0004 的 mip 布局，其余与 0003 相同
        if (!tex.isVideoMp4)
        {
            state.layoutVersion = 3;
        }
    }
    if (!reader.ok())
    {
        setFormatError(state.error, QStringLiteral("TEX 的 TEXB 头被截断"));
        return false;
    }
    if (*imageCount <= 0 || *imageCount > kMaxTexImages)
    {
        setFormatError(state.error, QStringLiteral("TEX 图像数非法：%1").arg(*imageCount));
        return false;
    }
    return true;
}

/**
 * @brief 读一级 mip 的尺寸与（必要时解压后的）数据。
 * @param state 解析状态；累计解出的字节数。
 * @param mip 输出 mip。
 * @return 成功返回 true。
 */
bool readMip(TexParseState& state, TexMip& mip)
{
    ByteReader& reader = state.reader;
    if (state.layoutVersion == 4)
    {
        // 视频布局的编辑器元数据：两个 int32、一段 json、一个 int32，解析器不使用
        reader.i32();
        reader.i32();
        reader.cString(kMaxTexConditionBytes);
        reader.i32();
    }
    const qint32 width = reader.i32();
    const qint32 height = reader.i32();
    bool lz4 = false;
    qint32 decompressedSize = 0;
    if (state.layoutVersion >= 2)
    {
        lz4 = reader.i32() == 1;
        decompressedSize = reader.i32();
    }
    const qint32 length = reader.i32();
    if (!reader.ok() || length < 0)
    {
        setFormatError(state.error, QStringLiteral("TEX mip 头被截断或长度非法"));
        return false;
    }
    if (!isValidEdge(width, height))
    {
        setFormatError(state.error,
                       QStringLiteral("TEX mip 尺寸越界：%1x%2").arg(width).arg(height));
        return false;
    }
    QByteArray data = reader.bytes(length);
    if (!reader.ok())
    {
        setFormatError(state.error, QStringLiteral("TEX mip 数据越界（声明 %1 字节）").arg(length));
        return false;
    }
    if (lz4)
    {
        // 先按声明大小核对累计上限，再分配解压缓冲
        if (decompressedSize < 0 ||
            state.totalBytes + static_cast<qint64>(decompressedSize) > kMaxTexTotalBytes)
        {
            setFormatError(state.error, QStringLiteral("TEX 解出的数据超过上限"));
            return false;
        }
        QString lz4Error;
        std::optional<QByteArray> unpacked = decompressLz4Block(data, decompressedSize, &lz4Error);
        if (!unpacked.has_value())
        {
            setFormatError(state.error, QStringLiteral("TEX mip 解压失败：%1").arg(lz4Error));
            return false;
        }
        data = std::move(*unpacked);
    }
    state.totalBytes += static_cast<qint64>(data.size());
    if (state.totalBytes > kMaxTexTotalBytes)
    {
        setFormatError(state.error, QStringLiteral("TEX 解出的数据超过上限"));
        return false;
    }
    mip.size = QSize(width, height);
    mip.pixels = std::move(data);
    return true;
}

/**
 * @brief 判断字节是否像 MP4（偏移 4 处为 `ftyp`）。
 * @param data 字节。
 * @return 像 MP4 返回 true。
 */
bool looksLikeMp4(const QByteArray& data)
{
    constexpr qsizetype kFtypOffset = 4;
    return data.size() >= kFtypOffset + 4 && data.mid(kFtypOffset, 4) == QByteArrayLiteral("ftyp");
}

/**
 * @brief 读一张图像的全部 mip，并按纹理类型整理成 `TexImage`。
 * @param state 解析状态。
 * @param tex 纹理（读取格式；视频时写入 `embeddedVideo`）。
 * @param image 输出图像。
 * @return 成功返回 true。
 */
bool readImage(TexParseState& state, TexFile& tex, TexImage& image)
{
    const qint32 mipCount = state.reader.i32();
    if (!state.reader.ok() || mipCount <= 0 || mipCount > kMaxTexMipLevels)
    {
        setFormatError(state.error, QStringLiteral("TEX mip 级数非法：%1").arg(mipCount));
        return false;
    }
    QList<TexMip> mips;
    mips.reserve(mipCount);
    for (qint32 level = 0; level < mipCount; ++level)
    {
        TexMip mip;
        if (!readMip(state, mip))
        {
            return false;
        }
        mips.append(std::move(mip));
    }

    const bool unknownContainer = state.freeImageFormat == kFreeImageUnknown;
    // 部分 TEXB0003 的视频纹理没有视频标志，按第 0 级数据的 MP4 特征补判
    if (tex.isVideoMp4 ||
        (unknownContainer && tex.images.isEmpty() && looksLikeMp4(mips.constFirst().pixels)))
    {
        tex.isVideoMp4 = true;
        if (tex.embeddedVideo.isEmpty())
        {
            tex.embeddedVideo = mips.constFirst().pixels;
        }
        return true;
    }
    if (!unknownContainer)
    {
        image.encodedImage = mips.constFirst().pixels;
        return true;
    }
    for (const TexMip& mip : std::as_const(mips))
    {
        const qint64 expected = expectedPixelBytes(tex.format, mip.size);
        if (expected >= 0 && static_cast<qint64>(mip.pixels.size()) < expected)
        {
            setFormatError(state.error, QStringLiteral("TEX mip 像素数据不足：%1 < %2 字节")
                                            .arg(mip.pixels.size())
                                            .arg(expected));
            return false;
        }
    }
    image.mips = std::move(mips);
    return true;
}

/**
 * @brief 读 GIF 纹理末尾的 TEXS 帧表并写进 `tex.frames`。
 * @param state 解析状态。
 * @param tex 输出纹理；成功时 `frames` 按文件顺序填好。
 * @return 结构完整且每帧的图像下标都在 `tex.images` 范围内返回 true。
 * @note 帧时长在文件里是秒（float），这里换算成毫秒；坐标原样保留（可为负表示翻转）。
 */
bool readFrameTable(TexParseState& state, TexFile& tex)
{
    ByteReader& reader = state.reader;
    const qint32 version = readVersionedMagic(reader, "TEXS");
    if (version < 1 || version > 3)
    {
        setFormatError(state.error, QStringLiteral("GIF 纹理缺少 TEXS 帧表"));
        return false;
    }
    const qint32 frameCount = reader.i32();
    if (version == 3)
    {
        reader.i32();  // 帧宽
        reader.i32();  // 帧高
    }
    if (!reader.ok() || frameCount < 0 || frameCount > kMaxTexImages)
    {
        setFormatError(state.error, QStringLiteral("TEXS 帧数非法：%1").arg(frameCount));
        return false;
    }
    if (reader.remaining() < static_cast<qsizetype>(frameCount) * kTexsFrameBytes)
    {
        setFormatError(state.error, QStringLiteral("TEXS 帧表被截断"));
        return false;
    }
    QList<TexFrame> frames;
    frames.reserve(frameCount);
    for (qint32 index = 0; index < frameCount; ++index)
    {
        TexFrame frame;
        frame.imageId = reader.i32();
        frame.durationMs = static_cast<qreal>(reader.f32()) * 1000.0;
        frame.x = reader.f32();
        frame.y = reader.f32();
        frame.width = reader.f32();
        frame.widthY = reader.f32();
        frame.heightX = reader.f32();
        frame.height = reader.f32();
        if (!reader.ok())
        {
            setFormatError(state.error, QStringLiteral("TEXS 帧表被截断"));
            return false;
        }
        // 帧引用的图像必须存在：否则渲染侧按下标取图会越界
        if (frame.imageId < 0 || frame.imageId >= tex.images.size())
        {
            setFormatError(
                state.error,
                QStringLiteral("TEXS 第 %1 帧的图像下标越界：%2").arg(index).arg(frame.imageId));
            return false;
        }
        // 非有限或为负的时长按 0 处理：播放侧会把它钳制到最小帧时长
        if (!qIsFinite(frame.durationMs) || frame.durationMs < 0.0)
        {
            frame.durationMs = 0.0;
        }
        frames.append(frame);
    }
    tex.frames = std::move(frames);
    return true;
}

/**
 * @brief 把 RGB565 展开成 8 位通道。
 * @param value 565 颜色。
 * @return {r, g, b}。
 */
std::array<qint32, 3> expand565(quint16 value)
{
    const qint32 red = (value >> 11) & 0x1F;
    const qint32 green = (value >> 5) & 0x3F;
    const qint32 blue = value & 0x1F;
    return {(red << 3) | (red >> 2), (green << 2) | (green >> 4), (blue << 3) | (blue >> 2)};
}

/**
 * @brief 解一个 BC1 颜色块的 4 色调色板（RGBA）。
 * @param reader 颜色块的读取器（两个 565 端点 + 32 位索引，共 8 字节），读出端点后前移 4 字节。
 * @param allowTransparent BC1 时为 true：端点 c0 <= c1 进入三色 + 透明模式；BC2 / BC3 固定四色。
 * @return 4 个 RGBA 颜色。
 */
std::array<std::array<qint32, 4>, 4> colorPalette(ByteReader& reader, bool allowTransparent)
{
    const quint16 raw0 = reader.u16();
    const quint16 raw1 = reader.u16();
    const std::array<qint32, 3> c0 = expand565(raw0);
    const std::array<qint32, 3> c1 = expand565(raw1);
    std::array<std::array<qint32, 4>, 4> palette{};
    palette[0] = {c0[0], c0[1], c0[2], 255};
    palette[1] = {c1[0], c1[1], c1[2], 255};
    const bool fourColor = !allowTransparent || raw0 > raw1;
    for (qsizetype channel = 0; channel < 3; ++channel)
    {
        if (fourColor)
        {
            palette[2][channel] = (2 * c0[channel] + c1[channel]) / 3;
            palette[3][channel] = (c0[channel] + 2 * c1[channel]) / 3;
        }
        else
        {
            palette[2][channel] = (c0[channel] + c1[channel]) / 2;
            palette[3][channel] = 0;
        }
    }
    palette[2][3] = 255;
    palette[3][3] = fourColor ? 255 : 0;
    return palette;
}

/**
 * @brief 解 BC2（显式 4 位）或 BC3（插值 3 位索引）的 16 个透明度。
 * @param reader 透明度块（8 字节）的读取器，读完前移 8 字节。
 * @param interpolated BC3 时为 true。
 * @return 按像素行优先排列的 16 个透明度。
 */
std::array<qint32, 16> alphaValues(ByteReader& reader, bool interpolated)
{
    const quint64 bits = reader.u64();
    std::array<qint32, 16> alpha{};
    if (!interpolated)
    {
        for (qsizetype pixel = 0; pixel < 16; ++pixel)
        {
            alpha[pixel] = static_cast<qint32>((bits >> (4 * pixel)) & 0xF) * 17;
        }
        return alpha;
    }
    const qint32 a0 = static_cast<qint32>(bits & 0xFF);
    const qint32 a1 = static_cast<qint32>((bits >> 8) & 0xFF);
    std::array<qint32, 8> palette{a0, a1, 0, 0, 0, 0, 0, 255};
    if (a0 > a1)
    {
        for (qint32 step = 1; step <= 6; ++step)
        {
            palette[step + 1] = ((7 - step) * a0 + step * a1) / 7;
        }
    }
    else
    {
        for (qint32 step = 1; step <= 4; ++step)
        {
            palette[step + 1] = ((5 - step) * a0 + step * a1) / 5;
        }
    }
    const quint64 indices = bits >> 16;
    for (qsizetype pixel = 0; pixel < 16; ++pixel)
    {
        alpha[pixel] = palette[static_cast<qsizetype>((indices >> (3 * pixel)) & 0x7)];
    }
    return alpha;
}

/**
 * @brief 把一个 4x4 块写进 RGBA8 输出（裁掉越过图像边界的像素）。
 * @param block 一个块的读取器（BC1 为 8 字节，BC2 / BC3 为 16 字节：透明度块在前、颜色块在后）。
 * @param format 块格式。
 * @param origin 块左上角像素坐标。
 * @param size 图像尺寸。
 * @param output 输出缓冲起始地址（宽 × 高 × 4 字节，调用方保证容量）。
 * @note 每像素都会调用到的热路径：直接写输出指针，避免 QByteArray 下标的分离检查。
 */
void decodeBlock(ByteReader block, TexPixelFormat format, QPoint origin, QSize size, char* output)
{
    const bool bc1 = format == TexPixelFormat::Dxt1;
    std::array<qint32, 16> alpha{};
    if (!bc1)
    {
        alpha = alphaValues(block, format == TexPixelFormat::Dxt5);
    }
    const auto palette = colorPalette(block, bc1);
    const quint32 indices = block.u32();
    for (qint32 row = 0; row < kBlockEdge; ++row)
    {
        for (qint32 column = 0; column < kBlockEdge; ++column)
        {
            const qint32 x = origin.x() + column;
            const qint32 y = origin.y() + row;
            if (x >= size.width() || y >= size.height())
            {
                continue;
            }
            const qint32 pixel = row * kBlockEdge + column;
            const auto& color = palette[(indices >> (2 * pixel)) & 0x3];
            const qsizetype offset =
                (static_cast<qsizetype>(y) * size.width() + x) * static_cast<qsizetype>(kRgbaBytes);
            char* target = output + offset;
            target[0] = static_cast<char>(color[0]);
            target[1] = static_cast<char>(color[1]);
            target[2] = static_cast<char>(color[2]);
            target[3] = static_cast<char>(bc1 ? color[3] : alpha[pixel]);
        }
    }
}
}  // namespace

std::optional<TexFile> parseTexFile(const QByteArray& bytes, QString* error)
{
    ByteReader reader(bytes);
    TexParseState state{reader, error};
    TexFile tex;
    qint32 imageCount = 0;
    if (!readTexHeader(state, tex) || !readImageContainerHeader(state, tex, &imageCount))
    {
        return std::nullopt;
    }
    for (qint32 index = 0; index < imageCount; ++index)
    {
        TexImage image;
        if (!readImage(state, tex, image))
        {
            return std::nullopt;
        }
        if (tex.isVideoMp4)
        {
            // 视频纹理只有一段 MP4，后续图像（若有）不再有意义
            return tex;
        }
        tex.images.append(std::move(image));
    }
    if (tex.isAnimated() && !readFrameTable(state, tex))
    {
        return std::nullopt;
    }
    return tex;
}

std::optional<QByteArray> decodeBlockCompressed(TexPixelFormat format, QSize size,
                                                const QByteArray& blocks, QString* error)
{
    if (format != TexPixelFormat::Dxt1 && format != TexPixelFormat::Dxt3 &&
        format != TexPixelFormat::Dxt5)
    {
        setFormatError(error,
                       QStringLiteral("不支持的块压缩格式：%1").arg(static_cast<qint32>(format)));
        return std::nullopt;
    }
    if (!isValidEdge(size.width(), size.height()))
    {
        setFormatError(
            error, QStringLiteral("块压缩尺寸越界：%1x%2").arg(size.width()).arg(size.height()));
        return std::nullopt;
    }
    const qint64 expected = expectedPixelBytes(format, size);
    if (static_cast<qint64>(blocks.size()) < expected)
    {
        setFormatError(
            error, QStringLiteral("块压缩数据不足：%1 < %2 字节").arg(blocks.size()).arg(expected));
        return std::nullopt;
    }
    const qint64 outputBytes = static_cast<qint64>(size.width()) * size.height() * kRgbaBytes;
    if (outputBytes > kMaxPkgEntryBytes)
    {
        setFormatError(error, QStringLiteral("块压缩解码输出过大：%1 字节").arg(outputBytes));
        return std::nullopt;
    }
    QByteArray output(static_cast<qsizetype>(outputBytes), '\0');
    char* target = output.data();
    ByteReader source(blocks);
    const qint64 blockBytes = format == TexPixelFormat::Dxt1 ? kBc1BlockBytes : kBc23BlockBytes;
    const qint32 blocksX = (size.width() + kBlockEdge - 1) / kBlockEdge;
    const qint32 blocksY = (size.height() + kBlockEdge - 1) / kBlockEdge;
    for (qint32 blockY = 0; blockY < blocksY; ++blockY)
    {
        for (qint32 blockX = 0; blockX < blocksX; ++blockX)
        {
            // 块数据已按 expected 校验过长度，sub() 不会越界
            decodeBlock(source.sub(static_cast<qsizetype>(blockBytes)), format,
                        QPoint(blockX * kBlockEdge, blockY * kBlockEdge), size, target);
        }
    }
    return output;
}
}  // namespace my_dock::wallpaper::format
