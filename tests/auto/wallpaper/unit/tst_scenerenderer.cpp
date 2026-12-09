/**
 * @file   tst_scenerenderer.cpp
 * @brief  SceneRenderer 单测：合成最小场景（内存拼 pkg /
 * 松散目录）渲染并按容差比对，另含真实样本用例。
 *
 * @details
 * - 合成场景的 scene.json、模型、材质与 TEX 都在用例里拼出来（TEX / PKG 字节见
 * `FormatTestBytes.hpp`）， 写进临时目录后交给渲染器；
 * - 没有 Vulkan 设备时渲染相关用例 QSKIP，打开失败路径不依赖设备照常执行；
 * - 真实样本用例读环境变量 `MYDOCK_WE_SAMPLE_PKG`（scene.pkg 路径）与 `MYDOCK_WE_ASSETS`
 *   （WE 内置 assets 目录，可选），渲染 2560×1440 并把 PNG 写到临时目录；未设置时 QSKIP。
 */
#include <QByteArray>
#include <QColor>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <optional>

#include "FormatTestBytes.hpp"
#include "wallpaper/common/render/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/common/types/RenderBackend.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"
#include "wallpaper/scene/SceneRenderer.hpp"

using my_dock::wallpaper::RenderBackendKind;
using my_dock::wallpaper::RenderBackendPreference;
using my_dock::wallpaper::SceneSource;
using my_dock::wallpaper::format::testing::ByteWriter;
using my_dock::wallpaper::format::testing::makePkg;
using my_dock::wallpaper::format::testing::makeTex;
using my_dock::wallpaper::format::testing::MipSpec;
using my_dock::wallpaper::format::testing::PkgFile;
using my_dock::wallpaper::format::testing::TexSpec;
using my_dock::wallpaper::scene::SceneRenderer;

namespace
{
/// 像素比对容差（8 位通道）。
constexpr qint32 kTolerance = 4;

/// TEX 像素格式字段：RGBA8888 / DXT1 / R8。
constexpr qint32 kTexRgba = 0;
constexpr qint32 kTexDxt1 = 7;
constexpr qint32 kTexR8 = 9;

/// TEXI 的 GIF 标志位。
constexpr quint32 kTexGifFlag = 0x4U;

/**
 * @brief 判断像素与期望颜色是否在容差内相等。
 * @param actual 实际像素（ARGB32 预乘）。
 * @param expected 期望颜色（不透明时预乘与非预乘相同）。
 * @return 四个通道差的绝对值都不超过 kTolerance 时返回 true。
 */
bool isNearColor(QRgb actual, const QColor& expected)
{
    return qAbs(qRed(actual) - expected.red()) <= kTolerance &&
           qAbs(qGreen(actual) - expected.green()) <= kTolerance &&
           qAbs(qBlue(actual) - expected.blue()) <= kTolerance &&
           qAbs(qAlpha(actual) - expected.alpha()) <= kTolerance;
}

/**
 * @brief 像素的文字描述（失败信息用）。
 * @param pixel 像素。
 * @return `r,g,b,a`。
 */
QString describe(QRgb pixel)
{
    return QStringLiteral("%1,%2,%3,%4")
        .arg(qRed(pixel))
        .arg(qGreen(pixel))
        .arg(qBlue(pixel))
        .arg(qAlpha(pixel));
}

/**
 * @brief 生成纯色 RGBA8 像素。
 * @param width 宽。
 * @param height 高。
 * @param color 颜色。
 * @return 紧密排列的像素字节。
 */
QByteArray solidRgba(qint32 width, qint32 height, const QColor& color)
{
    QByteArray bytes;
    for (qint32 index = 0; index < width * height; ++index)
    {
        bytes.append(static_cast<char>(color.red()));
        bytes.append(static_cast<char>(color.green()));
        bytes.append(static_cast<char>(color.blue()));
        bytes.append(static_cast<char>(color.alpha()));
    }
    return bytes;
}

/**
 * @brief 拼一张未压缩 RGBA8888 TEX（单级 mip）。
 * @param pixels 像素字节。
 * @param size 纹理尺寸。
 * @param imageSize 有效图像尺寸。
 * @return TEX 字节。
 */
QByteArray rgbaTex(const QByteArray& pixels, QSize size, QSize imageSize)
{
    TexSpec spec;
    spec.format = kTexRgba;
    spec.textureWidth = size.width();
    spec.textureHeight = size.height();
    spec.imageWidth = imageSize.width();
    spec.imageHeight = imageSize.height();
    MipSpec mip;
    mip.width = size.width();
    mip.height = size.height();
    mip.pixels = pixels;
    return makeTex(spec, {mip});
}

/**
 * @brief 模型 json。
 * @param name 资源名（材质 `materials/<name>.json`）。
 * @return 字节。
 */
QByteArray modelJson(const QString& name)
{
    return QStringLiteral(R"({"material":"materials/%1.json"})").arg(name).toUtf8();
}

/**
 * @brief 材质 json（单 pass，纹理槽 0 引用 `materials/<name>.tex`）。
 * @param name 资源名。
 * @param blending 混合模式原文。
 * @return 字节。
 */
QByteArray materialJson(const QString& name, const QString& blending)
{
    return QStringLiteral(
               R"({"passes":[{"shader":"genericimage4","blending":"%2","textures":["%1"]}]})")
        .arg(name, blending)
        .toUtf8();
}

/**
 * @brief scene.json 里的一个 image 对象。
 * @param id 对象 id。
 * @param name 资源名。
 * @param origin 中心点 `"x y z"`。
 * @param size 尺寸 `"w h"`。
 * @param extra 额外字段（以逗号开头的 JSON 片段，可为空）。
 * @return JSON 文本。
 */
QString imageObject(qint32 id, const QString& name, const QString& origin, const QString& size,
                    const QString& extra = QString())
{
    return QStringLiteral(
               R"({"id":%1,"name":"%2","image":"models/%2.json","origin":"%3","size":"%4"%5})")
        .arg(id)
        .arg(name, origin, size, extra);
}

/**
 * @brief 拼 scene.json。
 * @param width 正交投影宽。
 * @param height 正交投影高。
 * @param objects 对象 JSON 文本。
 * @return 字节。
 */
QByteArray sceneJson(qint32 width, qint32 height, const QStringList& objects)
{
    return QStringLiteral(R"({"camera":{"center":"0 0 -1","eye":"0 0 0","up":"0 1 0"},)"
                          R"("general":{"clearcolor":"0 0 0","clearenabled":true,)"
                          R"("orthogonalprojection":{"width":%1,"height":%2}},"objects":[%3]})")
        .arg(width)
        .arg(height)
        .arg(objects.join(QLatin1Char(',')))
        .toUtf8();
}

/**
 * @brief 把文件写进目录（自动建子目录）。
 * @param root 根目录。
 * @param path 相对路径。
 * @param bytes 内容。
 * @return 成功返回 true。
 */
bool writeFile(const QString& root, const QString& path, const QByteArray& bytes)
{
    const QString full = QDir(root).filePath(path);
    if (!QDir().mkpath(QFileInfo(full).absolutePath()))
    {
        return false;
    }
    QFile file(full);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

/**
 * @brief effect 的材质 json。
 * @param shader 着色器名。
 * @return 字节。
 */
QByteArray effectMaterial(const QString& shader)
{
    return QStringLiteral(R"({"passes":[{"shader":"%1"}]})").arg(shader).toUtf8();
}

/**
 * @brief effect 的顶点着色器：把全屏四边形交给顶点属性。
 * @return 源码。
 */
QByteArray effectVertexShader()
{
    return QByteArrayLiteral(
        "attribute vec2 a_Position;\n"
        "attribute vec2 a_TexCoord;\n"
        "varying vec2 v_TexCoord;\n"
        "void main()\n"
        "{\n"
        "    gl_Position = vec4(a_Position, 0.0, 1.0);\n"
        "    v_TexCoord = a_TexCoord;\n"
        "}\n");
}

/**
 * @brief 生成 effect.json。
 * @param passes pass 数组的 JSON 文本。
 * @param fbos FBO 数组的 JSON 文本，可为空。
 * @return 字节。
 */
QByteArray effectDocument(const QByteArray& passes, const QByteArray& fbos = QByteArray())
{
    return QByteArrayLiteral("{\"name\":\"test\",\"passes\":[") + passes +
           QByteArrayLiteral("],\"fbos\":[") + fbos + QByteArrayLiteral("]}");
}

/**
 * @brief 生成 effect 的一个 pass。
 * @param material 材质 json 路径。
 * @param bind `bind` 数组的 JSON 文本，可为空。
 * @param target 输出目标的 FBO 名，可为空。
 * @return JSON 文本。
 */
QByteArray effectPass(const QString& material, const QByteArray& bind = QByteArray(),
                      const QString& target = QString())
{
    QByteArray pass = QByteArrayLiteral("{\"material\":\"") + material.toUtf8() + '"';
    if (!bind.isEmpty())
    {
        pass += QByteArrayLiteral(",\"bind\":[") + bind + ']';
    }
    if (!target.isEmpty())
    {
        pass += QByteArrayLiteral(",\"target\":\"") + target.toUtf8() + '"';
    }
    pass += '}';
    return pass;
}

/**
 * @brief 场景对象上挂的 effect 数组字段。
 * @param entries effect 条目（`{"id":…,"file":…}` 的 JSON 文本）。
 * @return 以逗号开头的 JSON 片段。
 */
QString effectAttachment(const QStringList& entries)
{
    return QStringLiteral(R"(,"effects":[%1])").arg(entries.join(QLatin1Char(',')));
}

/**
 * @brief 一个 effect 条目。
 * @param id effect id。
 * @param file effect.json 的包内路径。
 * @return JSON 文本。
 */
QString effectEntry(qint32 id, const QString& file)
{
    return QStringLiteral(R"({"id":%1,"file":"%2"})").arg(id).arg(file);
}

/**
 * @brief 判断图像是不是纯色。
 * @param image 图像。
 * @return 每隔若干像素采样，全部相同时返回 true。
 */
bool isUniform(const QImage& image)
{
    const QRgb first = image.pixel(0, 0);
    const qint32 stepX = qMax(1, image.width() / 64);
    const qint32 stepY = qMax(1, image.height() / 64);
    for (qint32 y = 0; y < image.height(); y += stepY)
    {
        for (qint32 x = 0; x < image.width(); x += stepX)
        {
            if (image.pixel(x, y) != first)
            {
                return false;
            }
        }
    }
    return true;
}
}  // namespace

/**
 * @brief SceneRenderer 单测。
 */
class SceneRendererTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 探测 Vulkan 设备是否可用。
    void initTestCase();

    /// @brief 未打开时各查询与渲染返回空。
    void closed_rendererReportsNothing();

    /// @brief 来源为空、pkg 不存在、没有可渲染图层时打开失败。
    void open_failures();

    /// @brief pkg 场景：图层顺序、半透明混合、输出格式与尺寸。
    void pkg_rendersLayers();

    /// @brief 输出宽高比与场景不同：等比铺满后居中裁切。
    void pkg_coversAndCrops();

    /// @brief 纹理补齐区域不显示：按 imageSize 裁 UV。
    void pkg_cropsPaddedTexture();

    /// @brief 松散目录场景：project.json 指定主文件，BC1 / R8 纹理，跳过粒子对象。
    void looseDirectory_rendersFormats();

    /// @brief GIF 纹理：isAnimated 为 true，按时间切帧。
    void gif_switchesFrames();

    /// @brief effect 无法规划时只跳过该 effect：图层仍按基础纹理绘制，动态判据不变。
    void effect_failure_isSkipped();

    /// @brief effect 链把图层原图铺满中间目标，方向与主 pass 一致。
    void effect_chainCoversFullFrame();

    /// @brief `previous` 指向本 effect 的输入，而不是它自己刚写出的目标。
    void effect_previousIsEffectInput();

    /// @brief `g_TextureNResolution` 按实际绑定的纹理写入。
    void effect_textureResolutionBuiltin();

    /// @brief 不同 effect 的同下标 FBO 是两个独立目标。
    void effect_fboTargetsAreUniquePerName();

    /// @brief 渲染非法尺寸返回空；改变输出尺寸后照常渲染。
    void render_sizeHandling();

    /// @brief 真实样本：渲染本机 scene.pkg 到 2560×1440，结果写到临时目录。
    void realSample_renders();

    /// @brief 真实样本：挂着时间相关 effect 的场景要判为动态，且 t=0 与 t=2000ms 两帧不同。
    void realSample_animatesWithEffects();

private:
    /**
     * @brief 把文件拼成 pkg 写进临时目录并打开渲染器。
     * @param files 包内文件。
     * @param renderer 渲染器。
     * @return 打开成功返回 true。
     */
    bool openPkg(const QList<PkgFile>& files, SceneRenderer* renderer);

    QTemporaryDir m_dir;      ///< 用例共用的临时目录
    qint32 m_pkgCounter{0};   ///< 已写出的 pkg 个数（文件名用）
    bool m_hasVulkan{false};  ///< 是否有可用的 Vulkan 设备
    QString m_vulkanError;    ///< Vulkan 不可用的原因
};

bool SceneRendererTest::openPkg(const QList<PkgFile>& files, SceneRenderer* renderer)
{
    const QString projectDir = m_dir.filePath(QStringLiteral("pkg%1").arg(++m_pkgCounter));
    if (!QDir().mkpath(projectDir) ||
        !writeFile(projectDir, QStringLiteral("scene.pkg"), makePkg(files)))
    {
        return false;
    }
    SceneSource source;
    source.projectDir = projectDir;
    source.pkgPath = QDir(projectDir).filePath(QStringLiteral("scene.pkg"));
    QString error;
    const bool ok = renderer->open(source, RenderBackendPreference::Auto, &error);
    if (!ok)
    {
        qWarning().noquote() << "打开场景失败：" << error;
    }
    return ok;
}

void SceneRendererTest::initTestCase()
{
    QVERIFY2(m_dir.isValid(), qPrintable(m_dir.errorString()));
    const auto device =
        my_dock::wallpaper::rhi::createRenderDevice(RenderBackendKind::Vulkan, &m_vulkanError);
    m_hasVulkan = device != nullptr;
}

void SceneRendererTest::closed_rendererReportsNothing()
{
    SceneRenderer renderer;
    QVERIFY(!renderer.isOpen());
    QVERIFY(!renderer.backend().has_value());
    QVERIFY(!renderer.isAnimated());
    QVERIFY(renderer.sceneSize().isEmpty());
    QString error;
    QVERIFY(!renderer.render(QSize(4, 4), 0, &error).has_value());
    QVERIFY(!error.isEmpty());
    renderer.close();  // 未打开时 close 为空操作
}

void SceneRendererTest::open_failures()
{
    SceneRenderer renderer;
    QString error;
    QVERIFY(!renderer.open(SceneSource{}, RenderBackendPreference::Auto, &error));
    QVERIFY(!error.isEmpty());

    SceneSource missing;
    missing.pkgPath = m_dir.filePath(QStringLiteral("does-not-exist.pkg"));
    error.clear();
    QVERIFY(!renderer.open(missing, RenderBackendPreference::Auto, &error));
    QVERIFY(!error.isEmpty());

    // 只有粒子对象：没有可渲染图层，在创建设备之前就失败
    const QByteArray scene = sceneJson(8, 4, {QStringLiteral(R"({"id":1,"particle":"p.json"})")});
    QVERIFY(!openPkg({{"scene.json", scene}}, &renderer));
    QVERIFY(!renderer.isOpen());

    // 图层的纹理缺失：图层全部无法加载
    if (m_hasVulkan)
    {
        const QByteArray noTexture =
            sceneJson(8, 4, {imageObject(1, QStringLiteral("a"), "4 2 0", "8 4")});
        QVERIFY(!openPkg({{"scene.json", noTexture},
                          {"models/a.json", modelJson(QStringLiteral("a"))},
                          {"materials/a.json",
                           materialJson(QStringLiteral("a"), QStringLiteral("translucent"))}},
                         &renderer));
    }
}

void SceneRendererTest::pkg_rendersLayers()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 场景 8×4：底层红色铺满（normal = 不混合），上层绿色覆盖左半边、alpha 0.5
    const QStringList objects{
        imageObject(1, QStringLiteral("red"), "4 2 0", "8 4"),
        imageObject(2, QStringLiteral("green"), "2 2 0", "4 4", QStringLiteral(R"(,"alpha":0.5)"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/red.json", modelJson(QStringLiteral("red"))},
         {"materials/red.json", materialJson(QStringLiteral("red"), QStringLiteral("normal"))},
         {"materials/red.tex", rgbaTex(solidRgba(4, 4, Qt::red), {4, 4}, {4, 4})},
         {"models/green.json", modelJson(QStringLiteral("green"))},
         {"materials/green.json",
          materialJson(QStringLiteral("green"), QStringLiteral("translucent"))},
         {"materials/green.tex", rgbaTex(solidRgba(4, 4, QColor(0, 255, 0)), {4, 4}, {4, 4})}},
        &renderer));
    QVERIFY(renderer.isOpen());
    QCOMPARE(renderer.backend(), std::optional<RenderBackendKind>(RenderBackendKind::Vulkan));
    QCOMPARE(renderer.sceneSize(), QSize(8, 4));
    QVERIFY(!renderer.isAnimated());

    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QCOMPARE(frame->size(), QSize(16, 8));
    QCOMPARE(frame->format(), QImage::Format_ARGB32_Premultiplied);
    const QColor mixed(128, 128, 0);
    QVERIFY2(isNearColor(frame->pixel(3, 4), mixed), qPrintable(describe(frame->pixel(3, 4))));
    QVERIFY2(isNearColor(frame->pixel(12, 4), Qt::red), qPrintable(describe(frame->pixel(12, 4))));
    QVERIFY2(isNearColor(frame->pixel(0, 0), mixed), qPrintable(describe(frame->pixel(0, 0))));
    QVERIFY2(isNearColor(frame->pixel(15, 7), Qt::red), qPrintable(describe(frame->pixel(15, 7))));
}

void SceneRendererTest::pkg_coversAndCrops()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 场景 8×4：左 1/4 蓝、其余白；输出 8×8 时按高度铺满，可见场景 x = 2..6，蓝色被裁掉
    const QStringList objects{imageObject(1, QStringLiteral("white"), "4 2 0", "8 4"),
                              imageObject(2, QStringLiteral("blue"), "1 2 0", "2 4"),
                              imageObject(3, QStringLiteral("black"), "5 1 0", "2 2")};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/white.json", modelJson(QStringLiteral("white"))},
         {"materials/white.json", materialJson(QStringLiteral("white"), QStringLiteral("normal"))},
         {"materials/white.tex", rgbaTex(solidRgba(2, 2, Qt::white), {2, 2}, {2, 2})},
         {"models/blue.json", modelJson(QStringLiteral("blue"))},
         {"materials/blue.json", materialJson(QStringLiteral("blue"), QStringLiteral("normal"))},
         {"materials/blue.tex", rgbaTex(solidRgba(2, 2, Qt::blue), {2, 2}, {2, 2})},
         {"models/black.json", modelJson(QStringLiteral("black"))},
         {"materials/black.json", materialJson(QStringLiteral("black"), QStringLiteral("normal"))},
         {"materials/black.tex", rgbaTex(solidRgba(2, 2, Qt::black), {2, 2}, {2, 2})}},
        &renderer));

    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    // 输出每列对应 0.5 场景像素：x = 0..1 是场景 2..3（白），没有蓝色
    QVERIFY2(isNearColor(frame->pixel(0, 4), Qt::white), qPrintable(describe(frame->pixel(0, 4))));
    // 黑块在场景 x 4..6、y 0..2（下半）：输出 x 4..7、y 4..7
    QVERIFY2(isNearColor(frame->pixel(6, 6), Qt::black), qPrintable(describe(frame->pixel(6, 6))));
    QVERIFY2(isNearColor(frame->pixel(6, 1), Qt::white), qPrintable(describe(frame->pixel(6, 1))));
    QVERIFY2(isNearColor(frame->pixel(2, 6), Qt::white), qPrintable(describe(frame->pixel(2, 6))));
}

void SceneRendererTest::pkg_cropsPaddedTexture()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 纹理 4×2，有效图像只有左边 2×2（绿），右边补齐区域是红色，不应出现在输出里
    QByteArray pixels;
    for (qint32 row = 0; row < 2; ++row)
    {
        pixels += solidRgba(2, 1, QColor(0, 255, 0));
        pixels += solidRgba(2, 1, Qt::red);
    }
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(4, 4, {imageObject(1, QStringLiteral("pad"), "2 2 0", "4 4")})},
         {"models/pad.json", modelJson(QStringLiteral("pad"))},
         {"materials/pad.json", materialJson(QStringLiteral("pad"), QStringLiteral("normal"))},
         {"materials/pad.tex", rgbaTex(pixels, {4, 2}, {2, 2})}},
        &renderer));
    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    // 最右一列的采样点 u = 0.47，钳制在有效区内；线性过滤会混入少量补齐像素，只检查红色不占主导
    QVERIFY2(isNearColor(frame->pixel(1, 4), QColor(0, 255, 0)),
             qPrintable(describe(frame->pixel(1, 4))));
    QVERIFY2(qRed(frame->pixel(7, 4)) < qGreen(frame->pixel(7, 4)),
             qPrintable(describe(frame->pixel(7, 4))));
}

void SceneRendererTest::looseDirectory_rendersFormats()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    const QString root = m_dir.filePath(QStringLiteral("loose"));
    // BC1 纯蓝块：两个端点都是 565 蓝（0x001F），索引全 0
    ByteWriter block;
    block.u32(0x001F001FU).u32(0U);
    TexSpec bc1;
    bc1.format = kTexDxt1;
    bc1.textureWidth = 4;
    bc1.textureHeight = 4;
    bc1.imageWidth = 4;
    bc1.imageHeight = 4;
    MipSpec bc1Mip;
    bc1Mip.width = 4;
    bc1Mip.height = 4;
    bc1Mip.pixels = block.bytes();

    TexSpec r8;
    r8.format = kTexR8;
    r8.textureWidth = 2;
    r8.textureHeight = 2;
    r8.imageWidth = 2;
    r8.imageHeight = 2;
    MipSpec r8Mip;
    r8Mip.width = 2;
    r8Mip.height = 2;
    r8Mip.pixels = QByteArray(4, static_cast<char>(128));

    const QStringList objects{
        imageObject(1, QStringLiteral("bc"), "2 2 0", "4 4"),
        QStringLiteral(
            R"({"id":5,"name":"leaves","particle":"particles/p.json","origin":"1 1 0"})"),
        imageObject(2, QStringLiteral("gray"), "6 2 0", "4 4")};
    QVERIFY(writeFile(root, QStringLiteral("project.json"),
                      R"({"type":"scene","file":"main.json","title":"t"})"));
    QVERIFY(writeFile(root, QStringLiteral("main.json"), sceneJson(8, 4, objects)));
    QVERIFY(writeFile(root, QStringLiteral("models/bc.json"), modelJson(QStringLiteral("bc"))));
    QVERIFY(writeFile(root, QStringLiteral("materials/bc.json"),
                      materialJson(QStringLiteral("bc"), QStringLiteral("normal"))));
    QVERIFY(writeFile(root, QStringLiteral("materials/bc.tex"), makeTex(bc1, {bc1Mip})));
    QVERIFY(writeFile(root, QStringLiteral("models/gray.json"), modelJson(QStringLiteral("gray"))));
    QVERIFY(writeFile(root, QStringLiteral("materials/gray.json"),
                      materialJson(QStringLiteral("gray"), QStringLiteral("normal"))));
    QVERIFY(writeFile(root, QStringLiteral("materials/gray.tex"), makeTex(r8, {r8Mip})));

    SceneRenderer renderer;
    SceneSource source;
    source.projectDir = root;
    QString error;
    QVERIFY2(renderer.open(source, RenderBackendPreference::Vulkan, &error), qPrintable(error));
    const std::optional<QImage> frame = renderer.render(QSize(8, 4), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(frame->pixel(1, 2), Qt::blue), qPrintable(describe(frame->pixel(1, 2))));
    QVERIFY2(isNearColor(frame->pixel(6, 2), QColor(128, 128, 128)),
             qPrintable(describe(frame->pixel(6, 2))));

    // 重新打开另一个场景前会先关闭当前场景
    QVERIFY(!renderer.open(SceneSource{}, RenderBackendPreference::Auto, nullptr));
    QVERIFY(!renderer.isOpen());
}

void SceneRendererTest::gif_switchesFrames()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 一张 2×1 图像：左像素红、右像素蓝；两帧分别取左、右各 1 像素，每帧 0.1 秒
    TexSpec spec;
    spec.format = kTexRgba;
    spec.flags = kTexGifFlag;
    spec.textureWidth = 2;
    spec.textureHeight = 1;
    spec.imageWidth = 2;
    spec.imageHeight = 1;
    MipSpec mip;
    mip.width = 2;
    mip.height = 1;
    mip.pixels = solidRgba(1, 1, Qt::red) + solidRgba(1, 1, Qt::blue);
    ByteWriter frames;
    frames.cString("TEXS0003").i32(2).i32(1).i32(1);
    for (qint32 frame = 0; frame < 2; ++frame)
    {
        frames.i32(0).f32(0.1F);
        frames.f32(static_cast<float>(frame)).f32(0.0F);  // 子矩形左上角
        frames.f32(1.0F).f32(0.0F).f32(0.0F).f32(1.0F);   // 宽、宽向量 y、高向量 x、高
    }
    const QByteArray tex = makeTex(spec, {mip}) + frames.bytes();

    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(4, 4, {imageObject(1, QStringLiteral("gif"), "2 2 0", "4 4")})},
         {"models/gif.json", modelJson(QStringLiteral("gif"))},
         {"materials/gif.json", materialJson(QStringLiteral("gif"), QStringLiteral("normal"))},
         {"materials/gif.tex", tex}},
        &renderer));
    QVERIFY(renderer.isAnimated());

    QString error;
    const std::optional<QImage> first = renderer.render(QSize(4, 4), 0, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(first->pixel(1, 1), Qt::red), qPrintable(describe(first->pixel(1, 1))));
    const std::optional<QImage> second = renderer.render(QSize(4, 4), 150, &error);
    QVERIFY2(second.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(second->pixel(2, 2), Qt::blue), qPrintable(describe(second->pixel(2, 2))));
    // 200 毫秒后循环回第一帧
    const std::optional<QImage> looped = renderer.render(QSize(4, 4), 250, &error);
    QVERIFY2(looped.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(looped->pixel(1, 1), Qt::red), qPrintable(describe(looped->pixel(1, 1))));
}

void SceneRendererTest::effect_failure_isSkipped()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 图层挂着引用不存在 effect.json 的 effect：只跳过该 effect，图层照常按基础纹理绘制
    const QStringList objects{imageObject(
        1, QStringLiteral("fx"), "2 2 0", "4 4",
        QStringLiteral(R"(,"effects":[{"id":3,"file":"effects/missing/effect.json"}])"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(4, 4, objects)},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(solidRgba(1, 1, Qt::white), {1, 1}, {1, 1})}},
        &renderer));
    QVERIFY(renderer.isOpen());
    // effect 没有执行，场景不算动态
    QVERIFY(!renderer.isAnimated());

    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(frame->pixel(3, 3), Qt::white), qPrintable(describe(frame->pixel(3, 3))));
    QVERIFY2(isNearColor(frame->pixel(0, 0), Qt::white), qPrintable(describe(frame->pixel(0, 0))));
}

void SceneRendererTest::effect_chainCoversFullFrame()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 图层原图上半红、下半蓝，effect 直通：链输出的每一处都必须是图层内容
    QByteArray pixels;
    for (qint32 row = 0; row < 4; ++row)
    {
        pixels += solidRgba(8, 1, Qt::red);
    }
    for (qint32 row = 0; row < 4; ++row)
    {
        pixels += solidRgba(8, 1, Qt::blue);
    }
    const QStringList objects{imageObject(
        1, QStringLiteral("fx"), "4 4 0", "8 8",
        effectAttachment({effectEntry(3, QStringLiteral("effects/pass/effect.json"))}))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 8, objects)},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(pixels, {8, 8}, {8, 8})},
         {"effects/pass/effect.json",
          effectDocument(effectPass(QStringLiteral("materials/pass.json"),
                                    QByteArrayLiteral(R"({"name":"previous","index":0})")))},
         {"effects/pass/materials/pass.json", effectMaterial(QStringLiteral("pass"))},
         {"effects/pass/shaders/pass.vert", effectVertexShader()},
         {"effects/pass/shaders/pass.frag",
          QByteArrayLiteral("uniform sampler2D g_Texture0; // {\"material\": \"previous\"}\n"
                            "varying vec2 v_TexCoord;\n"
                            "void main()\n"
                            "{\n"
                            "    gl_FragColor = texSample2D(g_Texture0, v_TexCoord);\n"
                            "}\n")}},
        &renderer));
    QVERIFY(renderer.isOpen());
    // effect 不引用 g_Time，场景不算动态
    QVERIFY(!renderer.isAnimated());

    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(16, 16), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(frame->pixel(0, 0), Qt::red), qPrintable(describe(frame->pixel(0, 0))));
    QVERIFY2(isNearColor(frame->pixel(8, 2), Qt::red), qPrintable(describe(frame->pixel(8, 2))));
    QVERIFY2(isNearColor(frame->pixel(8, 13), Qt::blue), qPrintable(describe(frame->pixel(8, 13))));
    QVERIFY2(isNearColor(frame->pixel(15, 15), Qt::blue),
             qPrintable(describe(frame->pixel(15, 15))));
}

void SceneRendererTest::effect_previousIsEffectInput()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // pass 0 把图层原图换成红色写进 _rt_Used；pass 1 输出 previous（本 effect 的输入）
    const QStringList objects{imageObject(
        1, QStringLiteral("fx"), "4 4 0", "8 8",
        effectAttachment({effectEntry(3, QStringLiteral("effects/pass/effect.json"))}))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 8, objects)},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(solidRgba(8, 8, Qt::green), {8, 8}, {8, 8})},
         {"effects/pass/effect.json",
          effectDocument(effectPass(QStringLiteral("materials/red.json"), QByteArray(),
                                    QStringLiteral("_rt_Used")) +
                             QByteArrayLiteral(",") +
                             effectPass(QStringLiteral("materials/pass.json"),
                                        QByteArrayLiteral(R"({"name":"previous","index":0})")),
                         QByteArrayLiteral(R"({"name":"_rt_Used"})"))},
         {"effects/pass/materials/red.json", effectMaterial(QStringLiteral("red"))},
         {"effects/pass/materials/pass.json", effectMaterial(QStringLiteral("pass"))},
         {"effects/pass/shaders/red.vert", effectVertexShader()},
         {"effects/pass/shaders/red.frag",
          QByteArrayLiteral("void main()\n{\n    gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n}\n")},
         {"effects/pass/shaders/pass.vert", effectVertexShader()},
         {"effects/pass/shaders/pass.frag",
          QByteArrayLiteral("uniform sampler2D g_Texture0; // {\"material\": \"previous\"}\n"
                            "varying vec2 v_TexCoord;\n"
                            "void main()\n"
                            "{\n"
                            "    gl_FragColor = texSample2D(g_Texture0, v_TexCoord);\n"
                            "}\n")}},
        &renderer));
    QVERIFY(renderer.isOpen());
    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    // previous 是本 effect 的输入（图层原图），不是 pass 0 刚写出的红色
    QVERIFY2(isNearColor(frame->pixel(4, 4), Qt::green), qPrintable(describe(frame->pixel(4, 4))));
}

void SceneRendererTest::effect_textureResolutionBuiltin()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 8×8 图层：g_Texture0Resolution.z = 1/8，乘 8 得 1，输出满红
    const QStringList objects{imageObject(
        1, QStringLiteral("fx"), "4 4 0", "8 8",
        effectAttachment({effectEntry(3, QStringLiteral("effects/pass/effect.json"))}))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 8, objects)},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(solidRgba(8, 8, Qt::white), {8, 8}, {8, 8})},
         {"effects/pass/effect.json",
          effectDocument(effectPass(QStringLiteral("materials/pass.json"),
                                    QByteArrayLiteral(R"({"name":"previous","index":0})")))},
         {"effects/pass/materials/pass.json", effectMaterial(QStringLiteral("pass"))},
         {"effects/pass/shaders/pass.vert", effectVertexShader()},
         {"effects/pass/shaders/pass.frag",
          QByteArrayLiteral("uniform sampler2D g_Texture0; // {\"material\": \"previous\"}\n"
                            "uniform vec4 g_Texture0Resolution;\n"
                            "varying vec2 v_TexCoord;\n"
                            "void main()\n"
                            "{\n"
                            "    gl_FragColor = vec4(g_Texture0Resolution.z * 8.0, 0.0, 0.0, "
                            "1.0);\n"
                            "}\n")}},
        &renderer));
    QVERIFY(renderer.isOpen());
    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(frame->pixel(4, 4), Qt::red), qPrintable(describe(frame->pixel(4, 4))));
}

void SceneRendererTest::effect_fboTargetsAreUniquePerName()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 两个 effect 各声明一个 FBO：第二个 effect 写自己的目标，不能与第一个共用
    const QString objects = QStringLiteral(
        R"({"id":1,"name":"fx","image":"models/fx.json","origin":"4 4 0","size":"8 8","effects":[)"
        R"({"id":1,"file":"effects/a/effect.json"},{"id":2,"file":"effects/b/effect.json"}]})");
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 8, {objects})},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(solidRgba(8, 8, Qt::white), {8, 8}, {8, 8})},
         // effect A：写红色到 _rt_A
         {"effects/a/effect.json", effectDocument(effectPass(QStringLiteral("materials/a.json"),
                                                             QByteArray(), QStringLiteral("_rt_A")),
                                                  QByteArrayLiteral(R"({"name":"_rt_A"})"))},
         {"effects/a/materials/a.json", effectMaterial(QStringLiteral("a"))},
         {"effects/a/shaders/a.vert", effectVertexShader()},
         {"effects/a/shaders/a.frag",
          QByteArrayLiteral("void main()\n{\n    gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n}\n")},
         // effect B：采样 previous 但写蓝色到 _rt_B
         {"effects/b/effect.json",
          effectDocument(effectPass(QStringLiteral("materials/b.json"),
                                    QByteArrayLiteral(R"({"name":"previous","index":0})"),
                                    QStringLiteral("_rt_B")),
                         QByteArrayLiteral(R"({"name":"_rt_B"})"))},
         {"effects/b/materials/b.json", effectMaterial(QStringLiteral("b"))},
         {"effects/b/shaders/b.vert", effectVertexShader()},
         {"effects/b/shaders/b.frag",
          QByteArrayLiteral("uniform sampler2D g_Texture0; // {\"material\": \"previous\"}\n"
                            "varying vec2 v_TexCoord;\n"
                            "void main()\n"
                            "{\n"
                            "    gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0) + "
                            "texSample2D(g_Texture0, v_TexCoord) * 0.0;\n"
                            "}\n")}},
        &renderer));
    QVERIFY(renderer.isOpen());
    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    // 第二个 effect 的结果是蓝：它的目标与第一个 effect 的 _rt_A 不是同一个
    QVERIFY2(isNearColor(frame->pixel(4, 4), Qt::blue), qPrintable(describe(frame->pixel(4, 4))));
}

void SceneRendererTest::render_sizeHandling()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(4, 4, {imageObject(1, QStringLiteral("w"), "2 2 0", "4 4")})},
         {"models/w.json", modelJson(QStringLiteral("w"))},
         {"materials/w.json", materialJson(QStringLiteral("w"), QStringLiteral("normal"))},
         {"materials/w.tex", rgbaTex(solidRgba(1, 1, Qt::white), {1, 1}, {1, 1})}},
        &renderer));
    QString error;
    QVERIFY(!renderer.render(QSize(), 0, &error).has_value());
    QVERIFY(!renderer.render(QSize(0, 10), 0, &error).has_value());
    QVERIFY(!renderer.render(QSize(20000, 10), 0, &error).has_value());
    QVERIFY(!renderer.render(QSize(7681, 4321), 0, &error).has_value());

    for (const QSize size : {QSize(3, 5), QSize(64, 32), QSize(3, 5)})
    {
        const std::optional<QImage> frame = renderer.render(size, 0, &error);
        QVERIFY2(frame.has_value(), qPrintable(error));
        QCOMPARE(frame->size(), size);
        QVERIFY(isNearColor(frame->pixel(size.width() - 1, size.height() - 1), Qt::white));
    }

    // 移动后源对象为空，目标对象可继续渲染
    SceneRenderer moved(std::move(renderer));
    QVERIFY(moved.isOpen());
    QVERIFY(moved.render(QSize(4, 4), 0, &error).has_value());
}

void SceneRendererTest::realSample_renders()
{
    const QString pkgPath = qEnvironmentVariable("MYDOCK_WE_SAMPLE_PKG");
    if (pkgPath.isEmpty())
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    SceneSource source;
    source.pkgPath = pkgPath;
    source.projectDir = QFileInfo(pkgPath).absolutePath();
    source.weAssetsDir = qEnvironmentVariable("MYDOCK_WE_ASSETS");

    SceneRenderer renderer;
    // 生产路径（FrameProducer）会给纹理设解码上限；样本用例同样设限，覆盖
    // 「大图按上限缩小后解码」这条路径
    renderer.setTextureSizeLimit(QSize(2560, 1440));
    QString error;
    QElapsedTimer timer;
    timer.start();
    QVERIFY2(renderer.open(source, RenderBackendPreference::Auto, &error), qPrintable(error));
    const qint64 openMs = timer.elapsed();

    const QSize target(2560, 1440);
    timer.restart();
    const std::optional<QImage> frame = renderer.render(target, 0, &error);
    const qint64 firstMs = timer.elapsed();
    QVERIFY2(frame.has_value(), qPrintable(error));
    timer.restart();
    const std::optional<QImage> again = renderer.render(target, 33, &error);
    const qint64 secondMs = timer.elapsed();
    QVERIFY2(again.has_value(), qPrintable(error));

    QCOMPARE(frame->size(), target);
    QVERIFY(!frame->isNull());
    QVERIFY2(!isUniform(*frame), "渲染结果是纯色");

    const QString output =
        QDir(QDir::tempPath()).filePath(QStringLiteral("mydock_scene_sample.png"));
    QVERIFY2(frame->save(output, "PNG"), qPrintable(output));
    qInfo().noquote() << "场景构图" << renderer.sceneSize() << "动画" << renderer.isAnimated();
    qInfo().noquote() << "打开耗时" << openMs << "ms，首帧" << firstMs << "ms，第二帧" << secondMs
                      << "ms";
    qInfo().noquote() << "输出 PNG：" << QDir::toNativeSeparators(output);
}

void SceneRendererTest::realSample_animatesWithEffects()
{
    const QString pkgPath = qEnvironmentVariable("MYDOCK_WE_SAMPLE_PKG");
    if (pkgPath.isEmpty())
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    SceneSource source;
    source.pkgPath = pkgPath;
    source.projectDir = QFileInfo(pkgPath).absolutePath();
    source.weAssetsDir = qEnvironmentVariable("MYDOCK_WE_ASSETS");

    SceneRenderer renderer;
    QString error;
    QVERIFY2(renderer.open(source, RenderBackendPreference::Auto, &error), qPrintable(error));
    // 样本里挂着随 g_Time 变化的 effect，场景必须被判为动态
    QVERIFY2(renderer.isAnimated(), "挂着时间相关 effect 的场景没有被判为动态");

    const QSize target(1280, 720);
    const std::optional<QImage> first = renderer.render(target, 0, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    const std::optional<QImage> later = renderer.render(target, 2000, &error);
    QVERIFY2(later.has_value(), qPrintable(error));
    QCOMPARE(later->size(), target);

    // 逐像素比较：effect 生效时两帧必须有明显差异
    const QImage a = first->convertToFormat(QImage::Format_ARGB32);
    const QImage b = later->convertToFormat(QImage::Format_ARGB32);
    qint64 differing = 0;
    for (qint32 y = 0; y < a.height(); ++y)
    {
        const QRgb* rowA = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const QRgb* rowB = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (qint32 x = 0; x < a.width(); ++x)
        {
            if (rowA[x] != rowB[x])
            {
                ++differing;
            }
        }
    }
    const qreal ratio =
        static_cast<qreal>(differing) / (static_cast<qreal>(a.width()) * a.height());
    qInfo().noquote() << "t=0 与 t=2000ms 的差异像素比例" << ratio;
    QVERIFY2(ratio > 0.001,
             qPrintable(QStringLiteral("两帧几乎相同，effect 可能没有生效：%1").arg(ratio)));

    // 同一时刻重复渲染必须逐像素一致：确认差异来自时间，不是渲染噪声
    const std::optional<QImage> repeat = renderer.render(target, 0, &error);
    QVERIFY2(repeat.has_value(), qPrintable(error));
    QCOMPARE(repeat->convertToFormat(QImage::Format_ARGB32), a);

    const QString output =
        QDir(QDir::tempPath()).filePath(QStringLiteral("mydock_scene_t2000.png"));
    QVERIFY2(later->save(output, "PNG"), qPrintable(output));
    qInfo().noquote() << "输出 PNG：" << QDir::toNativeSeparators(output);
}
QTEST_GUILESS_MAIN(SceneRendererTest)

#include "tst_scenerenderer.moc"
