/**
 * @file   tst_texfile.cpp
 * @brief  TexFile 单测：TEXV / TEXI / TEXB / TEXS 解析、各像素格式、失败路径与 BC 块软件解码。
 *
 * @details
 * TEX 字节由 FormatTestBytes.hpp 合成；BC1 / BC2 / BC3 的期望值按标准算法手算：
 * 端点 0xF800（纯红）与 0x001F（纯蓝），三分插值 (2a + b) / 3 与 (a + 2b) / 3。
 */
#include <QByteArray>
#include <QSize>
#include <QString>
#include <QTest>

#include "FormatTestBytes.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/TexFile.hpp"

using my_dock::wallpaper::format::decodeBlockCompressed;
using my_dock::wallpaper::format::kMaxTexEdge;
using my_dock::wallpaper::format::kMaxTexMipLevels;
using my_dock::wallpaper::format::parseTexFile;
using my_dock::wallpaper::format::TexFile;
using my_dock::wallpaper::format::TexPixelFormat;
using my_dock::wallpaper::format::testing::ByteWriter;
using my_dock::wallpaper::format::testing::makeTex;
using my_dock::wallpaper::format::testing::MipSpec;
using my_dock::wallpaper::format::testing::TexSpec;
using my_dock::wallpaper::format::testing::writeMip;
using my_dock::wallpaper::format::testing::writeTexHeader;

namespace
{
/**
 * @brief 生成递增字节序列。
 * @param size 字节数。
 * @return 数据。
 */
QByteArray ramp(qsizetype size)
{
    QByteArray out(size, Qt::Uninitialized);
    for (qsizetype index = 0; index < size; ++index)
    {
        out[index] = static_cast<char>(index & 0xFF);
    }
    return out;
}

/**
 * @brief 构造 MipSpec。
 * @param width 宽。
 * @param height 高。
 * @param pixels 数据。
 * @param lz4 是否 LZ4 存放。
 * @return mip 参数。
 */
MipSpec mip(qint32 width, qint32 height, const QByteArray& pixels, bool lz4 = false)
{
    MipSpec spec;
    spec.width = width;
    spec.height = height;
    spec.pixels = pixels;
    spec.lz4 = lz4;
    return spec;
}

/**
 * @brief 读 RGBA8 输出里一个像素。
 * @param rgba 输出。
 * @param width 图像宽。
 * @param x 列。
 * @param y 行。
 * @return {r, g, b, a} 打包成 0xRRGGBBAA。
 */
quint32 pixelAt(const QByteArray& rgba, qint32 width, qint32 x, qint32 y)
{
    const qsizetype offset = (static_cast<qsizetype>(y) * width + x) * 4;
    quint32 value = 0;
    for (qsizetype channel = 0; channel < 4; ++channel)
    {
        value = (value << 8) | static_cast<quint8>(rgba.at(offset + channel));
    }
    return value;
}

/**
 * @brief 一个 BC1 颜色块：c0 = 纯红、c1 = 纯蓝，每行索引依次为 0、1、2、3。
 * @param swapEndpoints 为 true 时交换端点（c0 <= c1，进入三色 + 透明模式）。
 * @return 8 字节块。
 */
QByteArray bc1Block(bool swapEndpoints)
{
    ByteWriter writer;
    const quint32 red = 0xF800U;
    const quint32 blue = 0x001FU;
    const quint32 endpoints = swapEndpoints ? (blue | (red << 16)) : (red | (blue << 16));
    // 每字节 0xE4 = 0b11'10'01'00：一行四个像素的索引依次为 0、1、2、3
    writer.u32(endpoints).u32(0xE4E4E4E4U);
    return writer.bytes();
}
}  // namespace

/**
 * @brief TEX 纹理用例。
 */
class TexFileTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief RGBA8888 + TEXB0003：头字段、两级 mip、第 0 级 LZ4 解压。
    void parse_rgba8888_readsHeaderAndMips();
    /// @brief TEXB0001（无 LZ4 字段）的 R8 与 TEXB0002 的 RG88。
    void parse_olderContainers_r8AndRg88();
    /// @brief 块压缩格式的数据长度按块数校验。
    void parse_blockCompressed_checksLength();
    /// @brief FreeImage 封装的图片交出编码字节，不交 mip。
    void parse_freeImage_exposesEncodedImage();
    /// @brief TEXB0004 未知格式 + 视频标志：内嵌 MP4。
    void parse_texb4Video_exposesMp4();
    /// @brief TEXB0004 非视频按 TEXB0003 布局解析。
    void parse_texb4NonVideo_usesTexb3Layout();
    /// @brief GIF 标志要求 TEXS 帧表，帧表截断失败。
    void parse_gif_requiresFrameTable();
    /// @brief 未建模的格式值归到 Unknown，但仍能解析结构。
    void parse_unknownFormat_isUnknown();
    /// @brief magic 不对失败。
    void parse_badMagic_fails();
    /// @brief 任意位置截断都失败。
    void parse_truncated_fails();
    /// @brief mip 级数、图像数、尺寸超限失败。
    void parse_limits_fail();
    /// @brief LZ4 声明大小与实际不符失败。
    void parse_lz4SizeMismatch_fails();
    /// @brief BC1 四色模式的已知块。
    void decode_bc1FourColor_knownBlock();
    /// @brief BC1 三色 + 透明模式的已知块。
    void decode_bc1Transparent_knownBlock();
    /// @brief BC2 显式透明度。
    void decode_bc2_explicitAlpha();
    /// @brief BC3 插值透明度。
    void decode_bc3_interpolatedAlpha();
    /// @brief 非 4 倍数尺寸裁掉块外像素；多块按行排列。
    void decode_partialAndMultiBlock();
    /// @brief 格式不支持、数据不足、尺寸非法都失败。
    void decode_invalid_fails();
};

void TexFileTest::parse_rgba8888_readsHeaderAndMips()
{
    TexSpec spec;
    spec.format = 0;
    spec.flags = 2;
    spec.textureWidth = 4;
    spec.textureHeight = 2;
    spec.imageWidth = 3;
    spec.imageHeight = 2;
    const QByteArray level0 = ramp(4 * 2 * 4);
    const QByteArray level1 = ramp(2 * 1 * 4);
    const QByteArray bytes = makeTex(spec, {mip(4, 2, level0, true), mip(2, 1, level1)});
    QString error;
    const std::optional<TexFile> tex = parseTexFile(bytes, &error);
    QVERIFY2(tex.has_value(), qPrintable(error));
    QCOMPARE(tex->containerVersion, QStringLiteral("TEXV0005"));
    QCOMPARE(tex->imageContainerVersion, QStringLiteral("TEXB0003"));
    QCOMPARE(tex->format, TexPixelFormat::Rgba8888);
    QCOMPARE(tex->flags, 2U);
    QCOMPARE(tex->textureSize, QSize(4, 2));
    QCOMPARE(tex->imageSize, QSize(3, 2));
    QVERIFY(!tex->isAnimated());
    QVERIFY(!tex->isVideoMp4);
    QCOMPARE(tex->images.size(), 1);
    const auto& mips = tex->images.constFirst().mips;
    QCOMPARE(mips.size(), 2);
    QCOMPARE(mips.at(0).size, QSize(4, 2));
    QCOMPARE(mips.at(0).pixels, level0);
    QCOMPARE(mips.at(1).size, QSize(2, 1));
    QCOMPARE(mips.at(1).pixels, level1);
    QVERIFY(tex->images.constFirst().encodedImage.isEmpty());
}

void TexFileTest::parse_olderContainers_r8AndRg88()
{
    TexSpec r8;
    r8.format = 9;
    r8.containerVersion = 1;
    const QByteArray r8Pixels = ramp(5 * 3);
    std::optional<TexFile> tex = parseTexFile(makeTex(r8, {mip(5, 3, r8Pixels)}), nullptr);
    QVERIFY(tex.has_value());
    QCOMPARE(tex->format, TexPixelFormat::R8);
    QCOMPARE(tex->imageContainerVersion, QStringLiteral("TEXB0001"));
    QCOMPARE(tex->images.constFirst().mips.constFirst().pixels, r8Pixels);

    TexSpec rg88;
    rg88.format = 8;
    rg88.containerVersion = 2;
    const QByteArray rgPixels = ramp(4 * 4 * 2);
    tex = parseTexFile(makeTex(rg88, {mip(4, 4, rgPixels, true)}), nullptr);
    QVERIFY(tex.has_value());
    QCOMPARE(tex->format, TexPixelFormat::Rg88);
    QCOMPARE(tex->imageContainerVersion, QStringLiteral("TEXB0002"));
    QCOMPARE(tex->images.constFirst().mips.constFirst().pixels, rgPixels);
}

void TexFileTest::parse_blockCompressed_checksLength()
{
    // 6x6 的 DXT5：2x2 块 × 16 字节 = 64 字节
    TexSpec dxt5;
    dxt5.format = 4;
    std::optional<TexFile> tex = parseTexFile(makeTex(dxt5, {mip(6, 6, ramp(64))}), nullptr);
    QVERIFY(tex.has_value());
    QCOMPARE(tex->format, TexPixelFormat::Dxt5);

    TexSpec dxt3;
    dxt3.format = 6;
    tex = parseTexFile(makeTex(dxt3, {mip(4, 4, ramp(16))}), nullptr);
    QVERIFY(tex.has_value());
    QCOMPARE(tex->format, TexPixelFormat::Dxt3);

    // DXT1 4x8 需要 2 块 × 8 字节，只给 8 字节
    TexSpec dxt1;
    dxt1.format = 7;
    QString error;
    QVERIFY(!parseTexFile(makeTex(dxt1, {mip(4, 8, ramp(8))}), &error).has_value());
    QVERIFY(!error.isEmpty());
    // RGBA8888 少一个字节
    TexSpec rgba;
    QVERIFY(!parseTexFile(makeTex(rgba, {mip(2, 2, ramp(15))}), nullptr).has_value());
}

void TexFileTest::parse_freeImage_exposesEncodedImage()
{
    TexSpec spec;
    spec.format = 0;
    spec.freeImageFormat = 2;  // JPEG
    // 十六进制转义会吞掉后续的十六进制字符，这里拆成两段字面量
    const QByteArray jpeg = QByteArrayLiteral(
        "\xFF\xD8\xFF\xE0"
        "fake-jpeg");
    const std::optional<TexFile> tex =
        parseTexFile(makeTex(spec, {mip(4032, 2304, jpeg), mip(2016, 1152, "small")}), nullptr);
    QVERIFY(tex.has_value());
    QCOMPARE(tex->images.size(), 1);
    QCOMPARE(tex->images.constFirst().encodedImage, jpeg);
    QVERIFY(tex->images.constFirst().mips.isEmpty());
    QVERIFY(!tex->isVideoMp4);
}

void TexFileTest::parse_texb4Video_exposesMp4()
{
    TexSpec spec;
    spec.containerVersion = 4;
    spec.freeImageFormat = -1;
    spec.videoFlag = 1;
    const QByteArray mp4 = QByteArrayLiteral(
        "\x00\x00\x00\x18"
        "ftypmp42-video-payload");
    const std::optional<TexFile> tex = parseTexFile(makeTex(spec, {mip(1920, 1080, mp4)}), nullptr);
    QVERIFY(tex.has_value());
    QCOMPARE(tex->imageContainerVersion, QStringLiteral("TEXB0004"));
    QVERIFY(tex->isVideoMp4);
    QCOMPARE(tex->embeddedVideo, mp4);
}

void TexFileTest::parse_texb4NonVideo_usesTexb3Layout()
{
    TexSpec spec;
    spec.containerVersion = 4;
    spec.freeImageFormat = 13;  // PNG
    spec.videoFlag = 0;
    const QByteArray png = QByteArrayLiteral("\x89PNG\r\n\x1A\nfake");
    const std::optional<TexFile> tex = parseTexFile(makeTex(spec, {mip(8, 8, png)}), nullptr);
    QVERIFY(tex.has_value());
    QVERIFY(!tex->isVideoMp4);
    QCOMPARE(tex->images.constFirst().encodedImage, png);
}

void TexFileTest::parse_gif_requiresFrameTable()
{
    TexSpec spec;
    spec.format = 9;
    spec.flags = 0x4U;
    const QByteArray body = makeTex(spec, {mip(2, 2, ramp(4))});

    ByteWriter frames;
    frames.cString("TEXS0003").i32(2).i32(2).i32(2);
    for (qint32 frame = 0; frame < 2; ++frame)
    {
        frames.i32(0).f32(0.1F);
        for (qint32 field = 0; field < 6; ++field)
        {
            frames.f32(1.0F);
        }
    }
    QString error;
    const std::optional<TexFile> tex = parseTexFile(body + frames.bytes(), &error);
    QVERIFY2(tex.has_value(), qPrintable(error));
    QVERIFY(tex->isAnimated());
    // 帧表逐帧交出：秒换算成毫秒，坐标原样保留
    QCOMPARE(tex->frames.size(), qsizetype{2});
    QCOMPARE(tex->frames.at(0).imageId, 0);
    QVERIFY(qAbs(tex->frames.at(0).durationMs - 100.0) < 0.01);
    QCOMPARE(tex->frames.at(1).width, 1.0);
    QCOMPARE(tex->frames.at(1).height, 1.0);

    // 没有帧表、帧表截断、帧数非法
    QVERIFY(!parseTexFile(body, nullptr).has_value());
    QVERIFY(!parseTexFile(body + frames.bytes().chopped(4), nullptr).has_value());
    ByteWriter negative;
    negative.cString("TEXS0002").i32(-1);
    QVERIFY(!parseTexFile(body + negative.bytes(), nullptr).has_value());
}

void TexFileTest::parse_unknownFormat_isUnknown()
{
    TexSpec spec;
    spec.format = 12;  // BC7，本模块未建模
    const std::optional<TexFile> tex = parseTexFile(makeTex(spec, {mip(4, 4, ramp(16))}), nullptr);
    QVERIFY(tex.has_value());
    QCOMPARE(tex->format, TexPixelFormat::Unknown);
    QCOMPARE(tex->images.constFirst().mips.constFirst().pixels.size(), 16);
}

void TexFileTest::parse_badMagic_fails()
{
    QByteArray bytes = makeTex(TexSpec{}, {mip(1, 1, ramp(4))});
    QString error;
    QByteArray badContainer = bytes;
    badContainer[7] = '4';  // TEXV0004
    QVERIFY(!parseTexFile(badContainer, &error).has_value());
    QVERIFY(!error.isEmpty());

    QByteArray badInfo = bytes;
    badInfo[9] = 'X';  // XEXI0001
    QVERIFY(!parseTexFile(badInfo, nullptr).has_value());

    QByteArray noNul = bytes;
    noNul[8] = 'Z';  // magic 没有 NUL 结尾
    QVERIFY(!parseTexFile(noNul, nullptr).has_value());

    // TEXB 版本 5 不受支持
    const qsizetype texbAt = bytes.indexOf("TEXB0003");
    QVERIFY(texbAt > 0);
    QByteArray badTexb = bytes;
    badTexb[texbAt + 7] = '5';
    QVERIFY(!parseTexFile(badTexb, nullptr).has_value());

    QVERIFY(!parseTexFile(QByteArray(), nullptr).has_value());
}

void TexFileTest::parse_truncated_fails()
{
    TexSpec spec;
    const QByteArray bytes = makeTex(spec, {mip(2, 2, ramp(16), true), mip(1, 1, ramp(4))});
    QVERIFY(parseTexFile(bytes, nullptr).has_value());
    for (qsizetype cut = 0; cut < bytes.size(); ++cut)
    {
        QVERIFY2(!parseTexFile(bytes.left(cut), nullptr).has_value(),
                 qPrintable(QString::number(cut)));
    }
}

void TexFileTest::parse_limits_fail()
{
    TexSpec spec;
    // mip 级数为 0 与超过上限
    for (const qint32 count : {0, kMaxTexMipLevels + 1, -1})
    {
        ByteWriter writer;
        writeTexHeader(writer, spec, 1);
        writer.i32(count);
        for (qint32 level = 0; level < qMax(0, count); ++level)
        {
            writeMip(writer, 3, mip(1, 1, ramp(4)));
        }
        QVERIFY2(!parseTexFile(writer.bytes(), nullptr).has_value(),
                 qPrintable(QString::number(count)));
    }
    // 图像数为 0 与为负
    for (const qint32 images : {0, -5})
    {
        ByteWriter writer;
        writeTexHeader(writer, spec, images);
        QVERIFY(!parseTexFile(writer.bytes(), nullptr).has_value());
    }
    // mip 尺寸超过边长上限、为 0
    QVERIFY(!parseTexFile(makeTex(spec, {mip(kMaxTexEdge + 1, 1, ramp(4))}), nullptr).has_value());
    QVERIFY(!parseTexFile(makeTex(spec, {mip(0, 1, QByteArray())}), nullptr).has_value());
    // TEXI 尺寸为负
    TexSpec negative;
    negative.textureWidth = -1;
    QVERIFY(!parseTexFile(makeTex(negative, {mip(1, 1, ramp(4))}), nullptr).has_value());
    // mip 长度字段为负
    ByteWriter writer;
    writeTexHeader(writer, spec, 1);
    writer.i32(1).i32(1).i32(1).i32(0).i32(0).i32(-4);
    QVERIFY(!parseTexFile(writer.bytes(), nullptr).has_value());
}

void TexFileTest::parse_lz4SizeMismatch_fails()
{
    MipSpec level = mip(2, 2, ramp(16), true);
    level.declaredSize = 15;
    QString error;
    QVERIFY(!parseTexFile(makeTex(TexSpec{}, {level}), &error).has_value());
    QVERIFY(!error.isEmpty());
    level.declaredSize = 17;
    QVERIFY(!parseTexFile(makeTex(TexSpec{}, {level}), nullptr).has_value());
}

void TexFileTest::decode_bc1FourColor_knownBlock()
{
    QString error;
    const auto rgba =
        decodeBlockCompressed(TexPixelFormat::Dxt1, QSize(4, 4), bc1Block(false), &error);
    QVERIFY2(rgba.has_value(), qPrintable(error));
    QCOMPARE(rgba->size(), 4 * 4 * 4);
    for (qint32 row = 0; row < 4; ++row)
    {
        QCOMPARE(pixelAt(*rgba, 4, 0, row), 0xFF0000FFU);  // c0 红
        QCOMPARE(pixelAt(*rgba, 4, 1, row), 0x0000FFFFU);  // c1 蓝
        QCOMPARE(pixelAt(*rgba, 4, 2, row), 0xAA0055FFU);  // (2c0 + c1) / 3
        QCOMPARE(pixelAt(*rgba, 4, 3, row), 0x5500AAFFU);  // (c0 + 2c1) / 3
    }
}

void TexFileTest::decode_bc1Transparent_knownBlock()
{
    const auto rgba =
        decodeBlockCompressed(TexPixelFormat::Dxt1, QSize(4, 4), bc1Block(true), nullptr);
    QVERIFY(rgba.has_value());
    QCOMPARE(pixelAt(*rgba, 4, 0, 0), 0x0000FFFFU);  // c0 蓝
    QCOMPARE(pixelAt(*rgba, 4, 1, 0), 0xFF0000FFU);  // c1 红
    QCOMPARE(pixelAt(*rgba, 4, 2, 0), 0x7F007FFFU);  // (c0 + c1) / 2
    QCOMPARE(pixelAt(*rgba, 4, 3, 0), 0x00000000U);  // 透明黑
}

void TexFileTest::decode_bc2_explicitAlpha()
{
    ByteWriter writer;
    // 透明度：像素 0 = 15（→255），像素 1 = 0，像素 2 = 8（→136），其余 0
    writer.u64(0x80FULL).raw(bc1Block(false));
    const auto rgba =
        decodeBlockCompressed(TexPixelFormat::Dxt3, QSize(4, 4), writer.bytes(), nullptr);
    QVERIFY(rgba.has_value());
    QCOMPARE(pixelAt(*rgba, 4, 0, 0), 0xFF0000FFU);
    QCOMPARE(pixelAt(*rgba, 4, 1, 0), 0x0000FF00U);
    QCOMPARE(pixelAt(*rgba, 4, 2, 0), 0xAA005588U);
    // BC2 的颜色块固定四色：交换端点也不会出现透明黑
    ByteWriter swapped;
    swapped.u64(~0ULL).raw(bc1Block(true));
    const auto opaque =
        decodeBlockCompressed(TexPixelFormat::Dxt3, QSize(4, 4), swapped.bytes(), nullptr);
    QVERIFY(opaque.has_value());
    QCOMPARE(pixelAt(*opaque, 4, 3, 0), 0xAA0055FFU);
}

void TexFileTest::decode_bc3_interpolatedAlpha()
{
    ByteWriter writer;
    // a0 = 255、a1 = 0（八级插值）；像素 0 索引 1（→0）、像素 1 索引 2（→218）、像素 2 索引
    // 7（→36）
    const quint64 indices = 1ULL | (2ULL << 3) | (7ULL << 6);
    writer.u64(0xFFULL | (indices << 16)).raw(bc1Block(false));
    const auto rgba =
        decodeBlockCompressed(TexPixelFormat::Dxt5, QSize(4, 4), writer.bytes(), nullptr);
    QVERIFY(rgba.has_value());
    QCOMPARE(pixelAt(*rgba, 4, 0, 0), 0xFF000000U);
    QCOMPARE(pixelAt(*rgba, 4, 1, 0), 0x0000FFDAU);
    QCOMPARE(pixelAt(*rgba, 4, 2, 0), 0xAA005524U);
    QCOMPARE(pixelAt(*rgba, 4, 3, 0), 0x5500AAFFU);  // 索引 0 → a0

    // a0 = 0 <= a1 = 255（六级插值 + 0 / 255）：索引 6 → 0，索引 7 → 255，索引 2 → 51
    ByteWriter sixLevel;
    const quint64 sixIndices = 6ULL | (7ULL << 3) | (2ULL << 6);
    sixLevel.u64(0xFF00ULL | (sixIndices << 16)).raw(bc1Block(false));
    const auto six =
        decodeBlockCompressed(TexPixelFormat::Dxt5, QSize(4, 4), sixLevel.bytes(), nullptr);
    QVERIFY(six.has_value());
    QCOMPARE(static_cast<quint8>(six->at(3)), quint8{0});
    QCOMPARE(static_cast<quint8>(six->at(7)), quint8{255});
    QCOMPARE(static_cast<quint8>(six->at(11)), quint8{51});
}

void TexFileTest::decode_partialAndMultiBlock()
{
    // 2x2 只取块左上角 2x2
    const auto small =
        decodeBlockCompressed(TexPixelFormat::Dxt1, QSize(2, 2), bc1Block(false), nullptr);
    QVERIFY(small.has_value());
    QCOMPARE(small->size(), 2 * 2 * 4);
    QCOMPARE(pixelAt(*small, 2, 0, 1), 0xFF0000FFU);
    QCOMPARE(pixelAt(*small, 2, 1, 1), 0x0000FFFFU);

    // 8x4：两个块并排，第二块交换端点
    const QByteArray blocks = bc1Block(false) + bc1Block(true);
    const auto wide = decodeBlockCompressed(TexPixelFormat::Dxt1, QSize(8, 4), blocks, nullptr);
    QVERIFY(wide.has_value());
    QCOMPARE(pixelAt(*wide, 8, 0, 0), 0xFF0000FFU);
    QCOMPARE(pixelAt(*wide, 8, 4, 0), 0x0000FFFFU);
    QCOMPARE(pixelAt(*wide, 8, 7, 3), 0x00000000U);
}

void TexFileTest::decode_invalid_fails()
{
    QString error;
    QVERIFY(!decodeBlockCompressed(TexPixelFormat::Rgba8888, QSize(4, 4), QByteArray(64, 0), &error)
                 .has_value());
    QVERIFY(!error.isEmpty());
    QVERIFY(!decodeBlockCompressed(TexPixelFormat::Dxt1, QSize(8, 4), bc1Block(false), nullptr)
                 .has_value());
    QVERIFY(!decodeBlockCompressed(TexPixelFormat::Dxt5, QSize(4, 4), QByteArray(15, 0), nullptr)
                 .has_value());
    QVERIFY(!decodeBlockCompressed(TexPixelFormat::Dxt1, QSize(0, 4), bc1Block(false), nullptr)
                 .has_value());
    QVERIFY(!decodeBlockCompressed(TexPixelFormat::Dxt1, QSize(kMaxTexEdge + 1, 4),
                                   QByteArray(1024 * 1024, 0), nullptr)
                 .has_value());
}

QTEST_GUILESS_MAIN(TexFileTest)

#include "tst_texfile.moc"
