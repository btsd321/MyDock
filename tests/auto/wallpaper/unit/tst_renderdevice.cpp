/**
 * @file   tst_renderdevice.cpp
 * @brief  RenderDevice 单测：按后端参数化，覆盖纹理上传、清屏、四边形、混合、回读、句柄与参数校验。
 *
 * @details
 * 全局数据（`initTestCase_data`）给出 Vulkan / OpenGL 两行，每个用例按行各跑一次：
 * - 设备创建失败（没有驱动或适配器）时 QSKIP；
 * - OpenGL 后端没有实现，该行 QSKIP。
 * 绘制统一使用内置图层着色器（`layerProgram()`），像素按容差与期望值比对。
 */
#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QObject>
#include <QRectF>
#include <QTest>
#include <array>
#include <cstring>
#include <optional>
#include <utility>

#include <QMatrix4x4>

#include "wallpaper/common/render/rhi/RenderDevice.hpp"
#include "wallpaper/common/render/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/common/shader/ShaderSource.hpp"
#include "wallpaper/common/types/RenderBackend.hpp"

using my_dock::wallpaper::RenderBackendKind;
using my_dock::wallpaper::RenderBackendPreference;
using namespace my_dock::wallpaper::rhi;
using my_dock::wallpaper::scene::layerProgram;

namespace
{
/// 像素比对容差（8 位通道）。
constexpr qint32 kTolerance = 3;

/**
 * @brief 一个 RGBA8 像素。
 */
struct Rgba
{
    qint32 r{0};  ///< 红
    qint32 g{0};  ///< 绿
    qint32 b{0};  ///< 蓝
    qint32 a{0};  ///< 透明度
};

/**
 * @brief 读回读图像里的一个像素（原始字节，预乘）。
 * @param image `Format_RGBA8888_Premultiplied` 图像。
 * @param x 列。
 * @param y 行。
 * @return 像素。
 */
Rgba pixelAt(const QImage& image, qint32 x, qint32 y)
{
    const uchar* line = image.constScanLine(y) + static_cast<qsizetype>(x) * 4;
    return {line[0], line[1], line[2], line[3]};
}

/**
 * @brief 判断像素是否在容差内等于期望值。
 * @param actual 实际像素。
 * @param expected 期望像素。
 * @return 四个通道的差都不超过 `kTolerance` 时返回 true。
 */
bool isNear(const Rgba& actual, const Rgba& expected)
{
    return qAbs(actual.r - expected.r) <= kTolerance && qAbs(actual.g - expected.g) <= kTolerance &&
           qAbs(actual.b - expected.b) <= kTolerance && qAbs(actual.a - expected.a) <= kTolerance;
}

/**
 * @brief 像素转文本（失败信息用）。
 * @param pixel 像素。
 * @return `(r,g,b,a)`。
 */
QByteArray describe(const Rgba& pixel)
{
    return QByteArrayLiteral("(") + QByteArray::number(pixel.r) + ',' +
           QByteArray::number(pixel.g) + ',' + QByteArray::number(pixel.b) + ',' +
           QByteArray::number(pixel.a) + ')';
}

/**
 * @brief 生成纯色 RGBA8 像素数据。
 * @param size 尺寸。
 * @param color 颜色（非预乘原值）。
 * @return 紧密排列的字节。
 */
QByteArray solidPixels(QSize size, Rgba color)
{
    QByteArray bytes;
    const qsizetype count = static_cast<qsizetype>(size.width()) * size.height();
    bytes.reserve(count * 4);
    for (qsizetype index = 0; index < count; ++index)
    {
        bytes.append(static_cast<char>(color.r));
        bytes.append(static_cast<char>(color.g));
        bytes.append(static_cast<char>(color.b));
        bytes.append(static_cast<char>(color.a));
    }
    return bytes;
}

/**
 * @brief 按成员名把 float 数组写进 uniform 块。
 * @param program 着色器程序。
 * @param name 成员名。
 * @param values 数据。
 * @param count float 个数。
 * @param block uniform 块。
 */
void writeMember(const ShaderProgram& program, const QString& name, const float* values,
                 qint32 count, QByteArray* block)
{
    for (const UniformMember& member : program.uniforms)
    {
        if (member.name == name)
        {
            std::memcpy(block->data() + member.offset, values,
                        static_cast<size_t>(count) * sizeof(float));
            return;
        }
    }
}

/**
 * @brief 组装内置图层着色器的 uniform 块。
 * @param program 着色器程序。
 * @param mvp 变换（单位四边形 → 裁剪空间）。
 * @param color 颜色乘子（rgb）与透明度（a）。
 * @param uv 纹理坐标矩形。
 * @return uniform 字节。
 */
QByteArray layerUniforms(const ShaderProgram& program, const QMatrix4x4& mvp,
                         const std::array<float, 4>& color, const QRectF& uv = QRectF(0, 0, 1, 1))
{
    QByteArray block(program.uniformBlockBytes, '\0');
    writeMember(program, QStringLiteral("g_ModelViewProjectionMatrix"), mvp.constData(), 16,
                &block);
    writeMember(program, QStringLiteral("g_Color"), color.data(), 4, &block);
    const std::array<float, 4> rect{static_cast<float>(uv.x()), static_cast<float>(uv.y()),
                                    static_cast<float>(uv.width()),
                                    static_cast<float>(uv.height())};
    writeMember(program, QStringLiteral("g_UvRect"), rect.data(), 4, &block);
    return block;
}

/**
 * @brief 铺满整个目标的变换：单位四边形放大 2 倍，并把 y 翻成裁剪空间的「向下」。
 * @return 变换矩阵。
 */
QMatrix4x4 fullScreen()
{
    QMatrix4x4 matrix;
    matrix.scale(2.0F, -2.0F, 1.0F);
    return matrix;
}

/// 不透明白色乘子。
constexpr std::array<float, 4> kWhite{1.0F, 1.0F, 1.0F, 1.0F};
}  // namespace

/**
 * @brief RenderDevice 单测。
 */
class RenderDeviceTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 全局数据：Vulkan / OpenGL 两个后端。
    void initTestCase_data();

    /// @brief 每个用例前按当前行创建设备；不可用时 QSKIP。
    void init();

    /// @brief 每个用例后释放设备。
    void cleanup();

    /// @brief 设备描述与种类。
    void device_reportsKind();

    /// @brief 清屏色按预乘写入并原样读回。
    void clear_readsBackColor();

    /// @brief RGBA8 纹理上传后铺满绘制，方向自上而下、左右不翻转。
    void texture_rgba8_keepsOrientation();

    /// @brief 带多级 mip 与后端生成 mip 的 RGBA8 纹理都能创建。
    void texture_rgba8_mipLevels();

    /// @brief BC1 纹理原样上传并解出颜色。
    void texture_bc1_decodesOnDevice();

    /// @brief BC3 纹理原样上传并解出颜色与透明度。
    void texture_bc3_decodesOnDevice();

    /// @brief 只覆盖目标左半边的四边形。
    void draw_quad_coversLeftHalf();

    /// @brief 四种混合模式的结果。
    void blend_modes_data();
    void blend_modes();

    /// @brief 一个 pass 的输出作为下一个 pass 的纹理。
    void target_sampledByNextPass();

    /// @brief 连续多帧回读。
    void readback_multipleFrames();

    /// @brief 销毁后的句柄不再可用。
    void destroy_invalidatesHandles();

    /// @brief 同一程序重复创建管线，句柄独立释放。
    void pipeline_cacheSharesProgram();

    /// @brief ScopedHandle 的移动构造与移动赋值。
    void scopedHandle_moveSemantics();

    /// @brief 无效句柄与越界参数被拒绝。
    void invalid_inputsRejected();

private:
    /**
     * @brief 创建内置图层管线。
     * @param blend 混合模式。
     * @param program 输出：着色器程序。
     * @return 管线句柄。
     */
    PipelineHandle makePipeline(BlendMode blend, ShaderProgram* program);

    /**
     * @brief 创建纯色纹理。
     * @param size 尺寸。
     * @param color 颜色。
     * @return 纹理句柄。
     */
    TextureHandle makeSolidTexture(QSize size, Rgba color);

    /**
     * @brief 在目标上铺满绘制一张纹理并回读。
     * @param target 目标。
     * @param clear 清屏色。
     * @param pipeline 管线。
     * @param program 着色器程序。
     * @param texture 纹理。
     * @param color 颜色乘子。
     * @return 回读图像；失败返回空图像。
     */
    QImage drawFullScreen(TargetHandle target, const QColor& clear, PipelineHandle pipeline,
                          const ShaderProgram& program, TextureHandle texture,
                          const std::array<float, 4>& color);

    RenderDevicePtr m_device;  ///< 当前行的设备
};

void RenderDeviceTest::initTestCase_data()
{
    QTest::addColumn<qint32>("backend");
    QTest::newRow("vulkan") << static_cast<qint32>(RenderBackendKind::Vulkan);
    QTest::newRow("opengl") << static_cast<qint32>(RenderBackendKind::OpenGL);
}

void RenderDeviceTest::init()
{
    QFETCH_GLOBAL(qint32, backend);
    const auto kind = static_cast<RenderBackendKind>(backend);
    QString error;
    m_device = createRenderDevice(kind, &error);
    if (kind == RenderBackendKind::OpenGL)
    {
        QVERIFY(!m_device);
        QVERIFY(error.contains(QStringLiteral("未实现")));
        QSKIP("OpenGL 后端未实现");
    }
    if (!m_device)
    {
        QSKIP(qPrintable(QStringLiteral("Vulkan 设备不可用：") + error));
    }
}

void RenderDeviceTest::cleanup()
{
    m_device.reset();
}

PipelineHandle RenderDeviceTest::makePipeline(BlendMode blend, ShaderProgram* program)
{
    const bool premultiplied = blend == BlendMode::Opaque || blend == BlendMode::Normal;
    *program = layerProgram(premultiplied);
    PipelineDesc desc;
    desc.blend = blend;
    QString error;
    const PipelineHandle handle = m_device->createPipeline(desc, *program, &error);
    if (!handle.isValid())
    {
        qWarning().noquote() << "管线创建失败：" << error;
    }
    return handle;
}

TextureHandle RenderDeviceTest::makeSolidTexture(QSize size, Rgba color)
{
    TextureDesc desc;
    desc.size = size;
    desc.linearFilter = false;
    TextureData data;
    data.mips.append(solidPixels(size, color));
    QString error;
    const TextureHandle handle = m_device->createTexture(desc, data, &error);
    if (!handle.isValid())
    {
        qWarning().noquote() << "纹理创建失败：" << error;
    }
    return handle;
}

QImage RenderDeviceTest::drawFullScreen(TargetHandle target, const QColor& clear,
                                        PipelineHandle pipeline, const ShaderProgram& program,
                                        TextureHandle texture, const std::array<float, 4>& color)
{
    if (!m_device->beginPass(target, clear))
    {
        return {};
    }
    DrawCall call;
    call.pipeline = pipeline;
    call.textures[0] = texture;
    call.uniformData = layerUniforms(program, fullScreen(), color);
    m_device->draw(call);
    m_device->endPass();
    QImage image;
    QString error;
    if (!m_device->readback(target, &image, &error))
    {
        qWarning().noquote() << "回读失败：" << error;
        return {};
    }
    return image;
}

void RenderDeviceTest::device_reportsKind()
{
    QCOMPARE(m_device->kind(), RenderBackendKind::Vulkan);
    QVERIFY(!m_device->description().isEmpty());
    QVERIFY(m_device->supportsFormat(PixelFormat::Rgba8));

    // Auto 偏好在 Vulkan 可用时选中 Vulkan
    QString error;
    const RenderDevicePtr preferred =
        createPreferredRenderDevice(RenderBackendPreference::Auto, &error);
    QVERIFY2(preferred, qPrintable(error));
    QCOMPARE(preferred->kind(), RenderBackendKind::Vulkan);
    // 只要 OpenGL 时失败并写明原因
    QVERIFY(!createPreferredRenderDevice(RenderBackendPreference::OpenGL, &error));
    QVERIFY(error.contains(QStringLiteral("未实现")));
}

void RenderDeviceTest::clear_readsBackColor()
{
    QString error;
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(5, 3), PixelFormat::Rgba8, &error));
    QVERIFY2(target.isValid(), qPrintable(error));
    QVERIFY(m_device->beginPass(target.get(), QColor(255, 128, 0, 255)));
    m_device->endPass();
    QImage image;
    QVERIFY2(m_device->readback(target.get(), &image, &error), qPrintable(error));
    QCOMPARE(image.size(), QSize(5, 3));
    QCOMPARE(image.format(), QImage::Format_RGBA8888_Premultiplied);
    QVERIFY(isNear(pixelAt(image, 0, 0), {255, 128, 0, 255}));
    QVERIFY(isNear(pixelAt(image, 4, 2), {255, 128, 0, 255}));

    // 半透明清屏色按预乘写入
    QVERIFY(m_device->beginPass(target.get(), QColor(255, 255, 255, 128)));
    m_device->endPass();
    QVERIFY2(m_device->readback(target.get(), &image, &error), qPrintable(error));
    QVERIFY2(isNear(pixelAt(image, 2, 1), {128, 128, 128, 128}),
             describe(pixelAt(image, 2, 1)).constData());

    // 不清屏的 pass 保留上一帧内容
    QVERIFY(m_device->beginPass(target.get(), std::nullopt));
    m_device->endPass();
    QVERIFY2(m_device->readback(target.get(), &image, &error), qPrintable(error));
    QVERIFY(isNear(pixelAt(image, 0, 0), {128, 128, 128, 128}));
}

void RenderDeviceTest::texture_rgba8_keepsOrientation()
{
    // 2×2：左上红、右上绿、左下蓝、右下白
    TextureDesc desc;
    desc.size = QSize(2, 2);
    desc.linearFilter = false;
    TextureData data;
    data.mips.append(
        QByteArray("\xFF\x00\x00\xFF"
                   "\x00\xFF\x00\xFF"
                   "\x00\x00\xFF\xFF"
                   "\xFF\xFF\xFF\xFF",
                   16));
    QString error;
    const ScopedHandle<TextureHandle> texture(m_device.get(),
                                              m_device->createTexture(desc, data, &error));
    QVERIFY2(texture.isValid(), qPrintable(error));
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error));
    QVERIFY2(target.isValid(), qPrintable(error));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Opaque, &program));
    QVERIFY(pipeline.isValid());

    const QImage image =
        drawFullScreen(target.get(), Qt::black, pipeline.get(), program, texture.get(), kWhite);
    QVERIFY(!image.isNull());
    QVERIFY2(isNear(pixelAt(image, 0, 0), {255, 0, 0, 255}),
             describe(pixelAt(image, 0, 0)).constData());
    QVERIFY2(isNear(pixelAt(image, 1, 0), {0, 255, 0, 255}),
             describe(pixelAt(image, 1, 0)).constData());
    QVERIFY2(isNear(pixelAt(image, 0, 1), {0, 0, 255, 255}),
             describe(pixelAt(image, 0, 1)).constData());
    QVERIFY2(isNear(pixelAt(image, 1, 1), {255, 255, 255, 255}),
             describe(pixelAt(image, 1, 1)).constData());
}

void RenderDeviceTest::texture_rgba8_mipLevels()
{
    QString error;
    TextureDesc desc;
    desc.size = QSize(4, 2);
    desc.mipLevels = 3;
    TextureData data;
    data.mips = {solidPixels(QSize(4, 2), {10, 20, 30, 255}),
                 solidPixels(QSize(2, 1), {10, 20, 30, 255}),
                 solidPixels(QSize(1, 1), {10, 20, 30, 255})};
    const ScopedHandle<TextureHandle> explicitMips(m_device.get(),
                                                   m_device->createTexture(desc, data, &error));
    QVERIFY2(explicitMips.isValid(), qPrintable(error));

    TextureDesc generated;
    generated.size = QSize(16, 8);
    generated.mipLevels = 5;
    generated.generateMipmaps = true;
    TextureData base;
    base.mips.append(solidPixels(QSize(16, 8), {0, 255, 0, 255}));
    const ScopedHandle<TextureHandle> generatedMips(
        m_device.get(), m_device->createTexture(generated, base, &error));
    QVERIFY2(generatedMips.isValid(), qPrintable(error));

    // 缩小到 1×1 绘制会采样到最后一级 mip：颜色应与源一致
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(1, 1), PixelFormat::Rgba8, &error));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Opaque, &program));
    const QImage image = drawFullScreen(target.get(), Qt::black, pipeline.get(), program,
                                        generatedMips.get(), kWhite);
    QVERIFY(!image.isNull());
    QVERIFY2(isNear(pixelAt(image, 0, 0), {0, 255, 0, 255}),
             describe(pixelAt(image, 0, 0)).constData());
}

void RenderDeviceTest::texture_bc1_decodesOnDevice()
{
    if (!m_device->supportsFormat(PixelFormat::Bc1))
    {
        QSKIP("设备不支持 BC1 纹理");
    }
    // 一个 4×4 块：c0 = 红（565 0xF800）> c1 = 蓝（0x001F），四色模式，索引全 0
    TextureDesc desc;
    desc.size = QSize(4, 4);
    desc.format = PixelFormat::Bc1;
    desc.linearFilter = false;
    TextureData data;
    data.mips.append(QByteArray("\x00\xF8\x1F\x00\x00\x00\x00\x00", 8));
    QString error;
    const ScopedHandle<TextureHandle> texture(m_device.get(),
                                              m_device->createTexture(desc, data, &error));
    QVERIFY2(texture.isValid(), qPrintable(error));
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(4, 4), PixelFormat::Rgba8, &error));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Opaque, &program));
    const QImage image =
        drawFullScreen(target.get(), Qt::black, pipeline.get(), program, texture.get(), kWhite);
    QVERIFY(!image.isNull());
    QVERIFY2(isNear(pixelAt(image, 0, 0), {255, 0, 0, 255}),
             describe(pixelAt(image, 0, 0)).constData());
    QVERIFY2(isNear(pixelAt(image, 3, 3), {255, 0, 0, 255}),
             describe(pixelAt(image, 3, 3)).constData());
}

void RenderDeviceTest::texture_bc3_decodesOnDevice()
{
    if (!m_device->supportsFormat(PixelFormat::Bc3))
    {
        QSKIP("设备不支持 BC3 纹理");
    }
    // 透明度块：a0 = 128，a1 = 0，索引全 0；颜色块：c0 = 白，c1 = 黑，索引全 0
    TextureDesc desc;
    desc.size = QSize(4, 4);
    desc.format = PixelFormat::Bc3;
    desc.linearFilter = false;
    TextureData data;
    data.mips.append(
        QByteArray("\x80\x00\x00\x00\x00\x00\x00\x00"
                   "\xFF\xFF\x00\x00\x00\x00\x00\x00",
                   16));
    QString error;
    const ScopedHandle<TextureHandle> texture(m_device.get(),
                                              m_device->createTexture(desc, data, &error));
    QVERIFY2(texture.isValid(), qPrintable(error));
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(4, 4), PixelFormat::Rgba8, &error));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Opaque, &program));
    const QImage image =
        drawFullScreen(target.get(), Qt::black, pipeline.get(), program, texture.get(), kWhite);
    QVERIFY(!image.isNull());
    // Opaque 管线直接写出预乘结果：rgb = 1 × 128/255
    QVERIFY2(isNear(pixelAt(image, 1, 2), {128, 128, 128, 128}),
             describe(pixelAt(image, 1, 2)).constData());
}

void RenderDeviceTest::draw_quad_coversLeftHalf()
{
    QString error;
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(4, 4), PixelFormat::Rgba8, &error));
    const ScopedHandle<TextureHandle> texture(m_device.get(),
                                              makeSolidTexture(QSize(1, 1), {0, 255, 0, 255}));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Opaque, &program));
    QVERIFY(target.isValid() && texture.isValid() && pipeline.isValid());

    // 单位四边形 x ∈ [-0.5, 0.5] → 裁剪空间 [-1, 0]
    QMatrix4x4 mvp;
    mvp.translate(-0.5F, 0.0F, 0.0F);
    mvp.scale(1.0F, -2.0F, 1.0F);
    QVERIFY(m_device->beginPass(target.get(), QColor(0, 0, 255)));
    DrawCall call;
    call.pipeline = pipeline.get();
    call.textures[0] = texture.get();
    call.uniformData = layerUniforms(program, mvp, kWhite);
    m_device->draw(call);
    m_device->endPass();
    QImage image;
    QVERIFY2(m_device->readback(target.get(), &image, &error), qPrintable(error));
    for (qint32 y = 0; y < 4; ++y)
    {
        QVERIFY(isNear(pixelAt(image, 0, y), {0, 255, 0, 255}));
        QVERIFY(isNear(pixelAt(image, 1, y), {0, 255, 0, 255}));
        QVERIFY(isNear(pixelAt(image, 2, y), {0, 0, 255, 255}));
        QVERIFY(isNear(pixelAt(image, 3, y), {0, 0, 255, 255}));
    }
}

void RenderDeviceTest::blend_modes_data()
{
    QTest::addColumn<qint32>("blend");
    QTest::addColumn<QColor>("clear");
    QTest::addColumn<QColor>("source");
    QTest::addColumn<qreal>("alpha");
    QTest::addColumn<QColor>("expected");  // 预乘结果

    QTest::newRow("translucent-over-black")
        << static_cast<qint32>(BlendMode::Translucent) << QColor(0, 0, 0, 255)
        << QColor(255, 255, 255) << 0.5 << QColor(128, 128, 128, 255);
    QTest::newRow("translucent-over-transparent")
        << static_cast<qint32>(BlendMode::Translucent) << QColor(0, 0, 0, 0)
        << QColor(255, 255, 255) << 0.5 << QColor(128, 128, 128, 128);
    QTest::newRow("normal-over-black")
        << static_cast<qint32>(BlendMode::Normal) << QColor(0, 0, 0, 255) << QColor(255, 0, 0)
        << 0.5 << QColor(128, 0, 0, 255);
    QTest::newRow("additive") << static_cast<qint32>(BlendMode::Additive) << QColor(64, 64, 64, 255)
                              << QColor(255, 0, 0) << 1.0 << QColor(255, 64, 64, 255);
    QTest::newRow("additive-half")
        << static_cast<qint32>(BlendMode::Additive) << QColor(64, 64, 64, 255) << QColor(0, 255, 0)
        << 0.5 << QColor(64, 192, 64, 255);
    QTest::newRow("opaque") << static_cast<qint32>(BlendMode::Opaque) << QColor(0, 0, 255, 255)
                            << QColor(255, 255, 0) << 1.0 << QColor(255, 255, 0, 255);
}

void RenderDeviceTest::blend_modes()
{
    QFETCH(qint32, blend);
    QFETCH(QColor, clear);
    QFETCH(QColor, source);
    QFETCH(qreal, alpha);
    QFETCH(QColor, expected);

    QString error;
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error));
    const ScopedHandle<TextureHandle> texture(
        m_device.get(),
        makeSolidTexture(QSize(1, 1), {source.red(), source.green(), source.blue(), 255}));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(
        m_device.get(), makePipeline(static_cast<BlendMode>(blend), &program));
    QVERIFY(target.isValid() && texture.isValid() && pipeline.isValid());

    const std::array<float, 4> color{1.0F, 1.0F, 1.0F, static_cast<float>(alpha)};
    const QImage image =
        drawFullScreen(target.get(), clear, pipeline.get(), program, texture.get(), color);
    QVERIFY(!image.isNull());
    const Rgba actual = pixelAt(image, 1, 1);
    QVERIFY2(isNear(actual, {expected.red(), expected.green(), expected.blue(), expected.alpha()}),
             describe(actual).constData());
}

void RenderDeviceTest::target_sampledByNextPass()
{
    QString error;
    const ScopedHandle<TargetHandle> first(
        m_device.get(), m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error));
    const ScopedHandle<TargetHandle> second(
        m_device.get(), m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Opaque, &program));
    QVERIFY(first.isValid() && second.isValid() && pipeline.isValid());
    const TextureHandle firstTexture = m_device->targetTexture(first.get());
    QVERIFY(firstTexture.isValid());

    // 第一个 pass 清成黄色，第二个 pass 采样它并乘上 (1, 0, 1)：只剩红色
    QVERIFY(m_device->beginPass(first.get(), QColor(255, 255, 0)));
    m_device->endPass();
    QVERIFY(m_device->beginPass(second.get(), QColor(0, 0, 0)));
    DrawCall call;
    call.pipeline = pipeline.get();
    call.textures[0] = firstTexture;
    call.uniformData = layerUniforms(program, fullScreen(), {1.0F, 0.0F, 1.0F, 1.0F});
    m_device->draw(call);
    m_device->endPass();
    QImage image;
    QVERIFY2(m_device->readback(second.get(), &image, &error), qPrintable(error));
    QVERIFY2(isNear(pixelAt(image, 0, 0), {255, 0, 0, 255}),
             describe(pixelAt(image, 0, 0)).constData());
}

void RenderDeviceTest::readback_multipleFrames()
{
    QString error;
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(3, 3), PixelFormat::Rgba8, &error));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Translucent, &program));
    const ScopedHandle<TextureHandle> texture(m_device.get(),
                                              makeSolidTexture(QSize(1, 1), {255, 255, 255, 255}));
    for (qint32 frame = 0; frame < 5; ++frame)
    {
        const float alpha = static_cast<float>(frame) / 4.0F;
        const QImage image = drawFullScreen(target.get(), Qt::black, pipeline.get(), program,
                                            texture.get(), {1.0F, 1.0F, 1.0F, alpha});
        QVERIFY(!image.isNull());
        const qint32 expected = qRound(alpha * 255.0F);
        QVERIFY2(isNear(pixelAt(image, 1, 1), {expected, expected, expected, 255}),
                 describe(pixelAt(image, 1, 1)).constData());
    }
}

void RenderDeviceTest::destroy_invalidatesHandles()
{
    QString error;
    const TargetHandle target =
        m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error);
    QVERIFY(target.isValid());
    const TextureHandle targetTexture = m_device->targetTexture(target);
    QVERIFY(targetTexture.isValid());
    m_device->destroy(target);
    QVERIFY(!m_device->targetTexture(target).isValid());
    QVERIFY(!m_device->beginPass(target, Qt::black));
    QImage image;
    QVERIFY(!m_device->readback(target, &image, &error));

    // 销毁后的纹理在绘制里被跳过：目标保持清屏色
    const ScopedHandle<TargetHandle> output(
        m_device.get(), m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error));
    ShaderProgram program;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Opaque, &program));
    const TextureHandle texture = makeSolidTexture(QSize(1, 1), {255, 0, 0, 255});
    QVERIFY(texture.isValid());
    m_device->destroy(texture);
    image =
        drawFullScreen(output.get(), QColor(0, 0, 255), pipeline.get(), program, texture, kWhite);
    QVERIFY(!image.isNull());
    QVERIFY(isNear(pixelAt(image, 0, 0), {0, 0, 255, 255}));

    // 重复销毁与无效句柄是空操作
    m_device->destroy(texture);
    m_device->destroy(target);
    m_device->destroy(TextureHandle{});
    m_device->destroy(TargetHandle{});
    m_device->destroy(PipelineHandle{});

    // 帧内销毁纹理：本帧仍按录制时的资源完成
    const TextureHandle transient = makeSolidTexture(QSize(1, 1), {0, 255, 0, 255});
    QVERIFY(m_device->beginPass(output.get(), Qt::black));
    DrawCall call;
    call.pipeline = pipeline.get();
    call.textures[0] = transient;
    call.uniformData = layerUniforms(program, fullScreen(), kWhite);
    m_device->draw(call);
    m_device->destroy(transient);
    m_device->endPass();
    QVERIFY2(m_device->readback(output.get(), &image, &error), qPrintable(error));
    QVERIFY(isNear(pixelAt(image, 1, 1), {0, 255, 0, 255}));
}

void RenderDeviceTest::pipeline_cacheSharesProgram()
{
    ShaderProgram program;
    const PipelineHandle first = makePipeline(BlendMode::Translucent, &program);
    const PipelineHandle second = makePipeline(BlendMode::Translucent, &program);
    QVERIFY(first.isValid() && second.isValid());
    QVERIFY(first != second);
    m_device->destroy(first);

    // 释放一个句柄后另一个仍可绘制
    QString error;
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(1, 1), PixelFormat::Rgba8, &error));
    const ScopedHandle<TextureHandle> texture(m_device.get(),
                                              makeSolidTexture(QSize(1, 1), {255, 0, 0, 255}));
    const QImage image =
        drawFullScreen(target.get(), Qt::black, second, program, texture.get(), kWhite);
    QVERIFY(!image.isNull());
    QVERIFY(isNear(pixelAt(image, 0, 0), {255, 0, 0, 255}));
    m_device->destroy(second);
}

void RenderDeviceTest::scopedHandle_moveSemantics()
{
    QString error;
    ScopedHandle<TargetHandle> owner(
        m_device.get(), m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error));
    const TargetHandle raw = owner.get();
    QVERIFY(owner.isValid());

    // 移动构造：所有权转移，源变空
    ScopedHandle<TargetHandle> moved(std::move(owner));
    QVERIFY(!owner.isValid());  // NOLINT(bugprone-use-after-move)：验证移动后的状态
    QCOMPARE(moved.get(), raw);
    QVERIFY(m_device->targetTexture(raw).isValid());

    // 移动赋值：先释放自己原有的句柄
    ScopedHandle<TargetHandle> other(
        m_device.get(), m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error));
    const TargetHandle otherRaw = other.get();
    other = std::move(moved);
    QVERIFY(!m_device->targetTexture(otherRaw).isValid());
    QCOMPARE(other.get(), raw);
    QVERIFY(m_device->targetTexture(raw).isValid());

    // reset 释放
    other.reset();
    QVERIFY(!other.isValid());
    QVERIFY(!m_device->targetTexture(raw).isValid());

    // 默认构造与持有无效句柄的析构都是空操作
    const ScopedHandle<TextureHandle> empty;
    QVERIFY(!empty.isValid());
    const ScopedHandle<PipelineHandle> invalid(m_device.get(), PipelineHandle{});
    QVERIFY(!invalid.isValid());
}

void RenderDeviceTest::invalid_inputsRejected()
{
    QString error;
    TextureDesc desc;
    TextureData data;

    // 空尺寸与超出上限的尺寸
    desc.size = QSize(0, 4);
    data.mips = {QByteArray()};
    QVERIFY(!m_device->createTexture(desc, data, &error).isValid());
    QVERIFY(!error.isEmpty());
    desc.size = QSize(kMaxTextureEdge + 1, 1);
    data.mips = {QByteArray((kMaxTextureEdge + 1) * 4, '\0')};
    QVERIFY(!m_device->createTexture(desc, data, &error).isValid());

    // 数据长度与描述不符、mip 级数越界、级数与数据条数不符
    desc.size = QSize(2, 2);
    data.mips = {QByteArray(15, '\0')};
    QVERIFY(!m_device->createTexture(desc, data, &error).isValid());
    desc.mipLevels = 0;
    data.mips = {QByteArray(16, '\0')};
    QVERIFY(!m_device->createTexture(desc, data, &error).isValid());
    desc.mipLevels = kMaxMipLevels + 1;
    QVERIFY(!m_device->createTexture(desc, data, &error).isValid());
    desc.mipLevels = 3;  // 2×2 最多 2 级
    QVERIFY(!m_device->createTexture(desc, data, &error).isValid());
    desc.mipLevels = 2;
    QVERIFY(!m_device->createTexture(desc, data, &error).isValid());

    // 块压缩格式不允许由后端生成 mip
    TextureDesc bc;
    bc.size = QSize(8, 8);
    bc.format = PixelFormat::Bc1;
    bc.mipLevels = 2;
    bc.generateMipmaps = true;
    TextureData bcData;
    bcData.mips = {QByteArray(32, '\0')};
    QVERIFY(!m_device->createTexture(bc, bcData, &error).isValid());

    // 渲染目标尺寸与格式
    QVERIFY(!m_device->createRenderTarget(QSize(), PixelFormat::Rgba8, &error).isValid());
    QVERIFY(
        !m_device->createRenderTarget(QSize(16, kMaxTextureEdge + 1), PixelFormat::Rgba8, &error)
             .isValid());
    QVERIFY(!m_device->createRenderTarget(QSize(4, 4), PixelFormat::Bc1, &error).isValid());

    // 着色器：uniform 块超限、纹理槽超限、源码错误
    ShaderProgram program = layerProgram(false);
    program.uniformBlockBytes = static_cast<qint32>(kMaxUniformBytes) + 16;
    QVERIFY(!m_device->createPipeline(PipelineDesc{}, program, &error).isValid());
    program = layerProgram(false);
    program.textureSlotCount = kMaxTextureSlots + 1;
    QVERIFY(!m_device->createPipeline(PipelineDesc{}, program, &error).isValid());
    program = layerProgram(false);
    program.cacheKey = QStringLiteral("test/broken");
    program.fragmentGlsl = QByteArrayLiteral("#version 450\nvoid main() { undefined_call(); }\n");
    QVERIFY(!m_device->createPipeline(PipelineDesc{}, program, &error).isValid());
    QVERIFY(!error.isEmpty());

    // pass 状态：无效目标、重复 beginPass、pass 内 readback
    QVERIFY(!m_device->beginPass(TargetHandle{}, Qt::black));
    QVERIFY(!m_device->beginPass(TargetHandle{12345}, Qt::black));
    const ScopedHandle<TargetHandle> target(
        m_device.get(), m_device->createRenderTarget(QSize(2, 2), PixelFormat::Rgba8, &error));
    QVERIFY(target.isValid());
    QVERIFY(!m_device->targetTexture(TargetHandle{}).isValid());

    ShaderProgram layer;
    const ScopedHandle<PipelineHandle> pipeline(m_device.get(),
                                                makePipeline(BlendMode::Opaque, &layer));
    const ScopedHandle<TextureHandle> texture(m_device.get(),
                                              makeSolidTexture(QSize(1, 1), {255, 0, 0, 255}));
    QVERIFY(m_device->beginPass(target.get(), QColor(0, 0, 255)));
    QVERIFY(!m_device->beginPass(target.get(), QColor(0, 0, 255)));
    QImage image;
    QVERIFY(!m_device->readback(target.get(), &image, &error));

    // 非法绘制被跳过：无效管线、uniform 长度不符、顶点数越界、未知纹理句柄、采样当前目标
    DrawCall call;
    call.pipeline = PipelineHandle{};
    call.textures[0] = texture.get();
    call.uniformData = layerUniforms(layer, fullScreen(), kWhite);
    m_device->draw(call);
    call.pipeline = pipeline.get();
    call.uniformData.chop(4);
    m_device->draw(call);
    call.uniformData = layerUniforms(layer, fullScreen(), kWhite);
    call.vertexCount = 7;
    m_device->draw(call);
    call.vertexCount = 6;
    call.textures[0] = TextureHandle{777777};
    m_device->draw(call);
    call.textures[0] = m_device->targetTexture(target.get());
    m_device->draw(call);
    m_device->endPass();
    QVERIFY2(m_device->readback(target.get(), &image, &error), qPrintable(error));
    QVERIFY2(isNear(pixelAt(image, 0, 0), {0, 0, 255, 255}),
             describe(pixelAt(image, 0, 0)).constData());

    // pass 外的 draw 被跳过，readback 输出为空指针时失败
    m_device->draw(call);
    QVERIFY(!m_device->readback(target.get(), nullptr, &error));
}

QTEST_GUILESS_MAIN(RenderDeviceTest)

#include "tst_renderdevice.moc"
