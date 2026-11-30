/**
 * @file   tst_wesample.cpp
 * @brief  真实 Wallpaper Engine 样本的手工验证：列条目、解析 scene.json、解出主纹理第 0 级 mip。
 *
 * @details
 * 样本不入库。环境变量：
 * - `MYDOCK_WE_SAMPLE_PKG`：scene.pkg 路径；未设置时 pkg 相关用例 QSKIP；
 * - `MYDOCK_WE_SAMPLE_TEX`：要解的纹理条目（默认 `materials/1.tex`）；
 * - `MYDOCK_WE_SAMPLE_SIZE`：期望的图像尺寸 `宽x高`（可选，如 `4032x2304`）；
 * - `MYDOCK_WE_ASSETS`：WE 内置 assets 目录；设置时解析其中全部材质 / 模型 / effect json。
 *
 * @note 在 ctest 里默认全部跳过，不影响门禁；需要验证时手工设置环境变量后运行本可执行文件。
 */
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QRegularExpression>
#include <QString>
#include <QTest>
#include <QtGlobal>

#include "wallpaper/format/MaterialDocument.hpp"
#include "wallpaper/format/PkgArchive.hpp"
#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/format/TexFile.hpp"

using namespace my_dock::wallpaper::format;

/**
 * @brief 真实样本验证用例。
 */
class WeSampleTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 打开 pkg、列条目并逐条读取。
    void pkg_listsAndReadsEntries();
    /// @brief scene.json 能解析出相机、全局参数与对象。
    void pkg_parsesScene();
    /// @brief 主纹理第 0 级 mip 解成有效图像。
    void pkg_decodesMainTexture();
    /// @brief pkg 内所有 tex 都能解析。
    void pkg_parsesAllTextures();
    /// @brief WE 内置 assets 下的材质 / 模型 / effect json 都能解析。
    void assets_parseBuiltinJson();

private:
    /**
     * @brief 打开环境变量指定的样本 pkg。
     * @return 容器；未设置环境变量时返回空指针（调用方 QSKIP）。
     */
    std::unique_ptr<PkgArchive> openSample();
};

std::unique_ptr<PkgArchive> WeSampleTest::openSample()
{
    const QString path = qEnvironmentVariable("MYDOCK_WE_SAMPLE_PKG");
    if (path.isEmpty())
    {
        return nullptr;
    }
    QString error;
    auto archive = PkgArchive::open(path, &error);
    if (!archive)
    {
        qWarning() << "打开样本失败：" << error;
    }
    return archive;
}

void WeSampleTest::pkg_listsAndReadsEntries()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_WE_SAMPLE_PKG"))
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    const auto archive = openSample();
    QVERIFY(archive);
    qInfo() << "版本" << archive->version() << "条目数" << archive->entries().size();
    QVERIFY(!archive->entries().isEmpty());
    for (const PkgEntry& entry : archive->entries())
    {
        QString error;
        const auto data = archive->readEntry(entry, &error);
        QVERIFY2(data.has_value(), qPrintable(entry.path + QStringLiteral("：") + error));
        qInfo().noquote() << QStringLiteral("  %1  offset=%2 length=%3 read=%4")
                                 .arg(entry.path)
                                 .arg(entry.offset)
                                 .arg(entry.length)
                                 .arg(data->size());
    }
}

void WeSampleTest::pkg_parsesScene()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_WE_SAMPLE_PKG"))
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    const auto archive = openSample();
    QVERIFY(archive);
    QString error;
    const auto json = archive->read(QStringLiteral("scene.json"), &error);
    QVERIFY2(json.has_value(), qPrintable(error));
    const auto scene = parseSceneDocument(*json, &error);
    QVERIFY2(scene.has_value(), qPrintable(error));
    qInfo() << "camera center" << scene->camera.center << "eye" << scene->camera.eye << "up"
            << scene->camera.up;
    qInfo() << "general clear" << scene->general.clearColor << "ortho"
            << scene->general.orthogonalSize << "bloom" << scene->general.bloom << "extra keys"
            << scene->general.extra.size();
    QVERIFY(!scene->objects.isEmpty());
    for (const SceneObject& object : scene->objects)
    {
        qInfo().noquote() << QStringLiteral("  #%1 kind=%2 name=%3 image=%4 effects=%5 size=%6x%7")
                                 .arg(object.id)
                                 .arg(static_cast<qint32>(object.kind))
                                 .arg(object.name, object.image)
                                 .arg(object.effects.size())
                                 .arg(object.size.x())
                                 .arg(object.size.y());
        // image 对象引用的模型若在包内，应能解析并引用材质
        if (object.kind == SceneObjectKind::Image && archive->find(object.image).has_value())
        {
            const auto modelBytes = archive->read(object.image, &error);
            QVERIFY2(modelBytes.has_value(), qPrintable(error));
            const auto model = parseModelDocument(*modelBytes, &error);
            QVERIFY2(model.has_value(), qPrintable(error));
            if (archive->find(model->material).has_value())
            {
                const auto material =
                    parseMaterialDocument(*archive->read(model->material, nullptr), &error);
                QVERIFY2(material.has_value(), qPrintable(model->material + error));
            }
        }
    }
}

void WeSampleTest::pkg_decodesMainTexture()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_WE_SAMPLE_PKG"))
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    const auto archive = openSample();
    QVERIFY(archive);
    QString texPath = qEnvironmentVariable("MYDOCK_WE_SAMPLE_TEX");
    if (texPath.isEmpty())
    {
        texPath = QStringLiteral("materials/1.tex");
    }
    QString error;
    const auto bytes = archive->read(texPath, &error);
    QVERIFY2(bytes.has_value(), qPrintable(error));
    const auto tex = parseTexFile(*bytes, &error);
    QVERIFY2(tex.has_value(), qPrintable(error));
    qInfo() << tex->containerVersion << tex->imageContainerVersion << "format"
            << static_cast<qint32>(tex->format) << "flags" << tex->flags << "texture"
            << tex->textureSize << "image" << tex->imageSize << "images" << tex->images.size();
    QVERIFY(!tex->images.isEmpty());

    const TexImage& image = tex->images.constFirst();
    QImage decoded;
    if (!image.encodedImage.isEmpty())
    {
        decoded = QImage::fromData(image.encodedImage);
    }
    else
    {
        QVERIFY(!image.mips.isEmpty());
        const TexMip& mip = image.mips.constFirst();
        QByteArray rgba = mip.pixels;
        if (tex->format == TexPixelFormat::Dxt1 || tex->format == TexPixelFormat::Dxt3 ||
            tex->format == TexPixelFormat::Dxt5)
        {
            const auto unpacked = decodeBlockCompressed(tex->format, mip.size, mip.pixels, &error);
            QVERIFY2(unpacked.has_value(), qPrintable(error));
            rgba = *unpacked;
        }
        else if (tex->format != TexPixelFormat::Rgba8888)
        {
            QSKIP("只验证 RGBA8888 与块压缩格式的直接解码");
        }
        // 先核对长度再包成 QImage，避免按宽高读越界
        const qint64 needed = static_cast<qint64>(mip.size.width()) * mip.size.height() * 4;
        QVERIFY(static_cast<qint64>(rgba.size()) >= needed);
        decoded = QImage(reinterpret_cast<const uchar*>(rgba.constData()), mip.size.width(),
                         mip.size.height(), QImage::Format_RGBA8888)
                      .copy();
    }
    QVERIFY(!decoded.isNull());
    qInfo() << "mip0 解码尺寸" << decoded.size();

    const QString expected = qEnvironmentVariable("MYDOCK_WE_SAMPLE_SIZE");
    const QRegularExpressionMatch match =
        QRegularExpression(QStringLiteral("^(\\d+)x(\\d+)$")).match(expected);
    if (match.hasMatch())
    {
        const QSize want(match.captured(1).toInt(), match.captured(2).toInt());
        // FreeImage 封装的图像按图像实际尺寸编码；原始像素按 mip 尺寸，采样时再用 imageSize 裁
        QVERIFY(decoded.size() == want || tex->imageSize == want);
        QCOMPARE(tex->imageSize, want);
    }
}

void WeSampleTest::pkg_parsesAllTextures()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_WE_SAMPLE_PKG"))
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    const auto archive = openSample();
    QVERIFY(archive);
    for (const PkgEntry& entry : archive->entries())
    {
        if (!entry.path.endsWith(QStringLiteral(".tex"), Qt::CaseInsensitive))
        {
            continue;
        }
        QString error;
        const auto bytes = archive->readEntry(entry, &error);
        QVERIFY2(bytes.has_value(), qPrintable(error));
        const auto tex = parseTexFile(*bytes, &error);
        QVERIFY2(tex.has_value(), qPrintable(entry.path + QStringLiteral("：") + error));
        const TexImage& first = tex->images.isEmpty() ? TexImage() : tex->images.constFirst();
        qInfo().noquote() << QStringLiteral(
                                 "  %1  %2 format=%3 flags=%4 image=%5x%6 mips=%7 "
                                 "encoded=%8 video=%9")
                                 .arg(entry.path, tex->imageContainerVersion)
                                 .arg(static_cast<qint32>(tex->format))
                                 .arg(tex->flags)
                                 .arg(tex->imageSize.width())
                                 .arg(tex->imageSize.height())
                                 .arg(first.mips.size())
                                 .arg(first.encodedImage.size())
                                 .arg(tex->isVideoMp4);
    }
}

void WeSampleTest::assets_parseBuiltinJson()
{
    const QString root = qEnvironmentVariable("MYDOCK_WE_ASSETS");
    if (root.isEmpty())
    {
        QSKIP("未设置 MYDOCK_WE_ASSETS");
    }
    qint32 materials = 0;
    qint32 models = 0;
    qint32 effects = 0;
    QStringList failures;
    QDirIterator it(root, {QStringLiteral("*.json")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
    {
        const QString path = it.next();
        const QString relative = path.mid(root.size()).replace(QLatin1Char('\\'), QLatin1Char('/'));
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
        {
            continue;
        }
        const QByteArray bytes = file.readAll();
        QString error;
        // 只校验三类文件；预览工程、预设等其他 json 不在本模块范围
        if (relative.startsWith(QStringLiteral("/materials/")))
        {
            ++materials;
            if (!parseMaterialDocument(bytes, &error).has_value())
            {
                failures.append(relative + QStringLiteral("：") + error);
            }
        }
        else if (relative.startsWith(QStringLiteral("/models/")))
        {
            ++models;
            if (!parseModelDocument(bytes, &error).has_value())
            {
                failures.append(relative + QStringLiteral("：") + error);
            }
        }
        else if (relative.startsWith(QStringLiteral("/effects/")) &&
                 relative.endsWith(QStringLiteral("/effect.json")))
        {
            ++effects;
            if (!parseEffectDocument(bytes, &error).has_value())
            {
                failures.append(relative + QStringLiteral("：") + error);
            }
        }
    }
    qInfo() << "materials" << materials << "models" << models << "effects" << effects << "failures"
            << failures.size();
    for (const QString& failure : std::as_const(failures))
    {
        qInfo().noquote() << "  " << failure;
    }
    QVERIFY(materials + models + effects > 0);
    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QLatin1Char('\n'))));
}

QTEST_GUILESS_MAIN(WeSampleTest)

#include "tst_wesample.moc"
