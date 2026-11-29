/**
 * @file   tst_desktopwallpaper.cpp
 * @brief  DesktopWallpaper 的单元测试：铺满尺寸、模糊效果与失败降级。
 *
 * @details
 * 用例用 QTemporaryDir 在临时目录里生成一张棋盘格 PNG 作为壁纸源，
 * 全程只做位图运算，不显示窗口，因此可以在普通 ctest 里跑（不需要 MYDOCK_GUI_TESTS）。
 *
 * @note
 * - 断言只看尺寸与「像素是否变化」，不比对具体像素值：不同平台上 QImage 的缩放实现
 *   允许存在细微差异，写死像素会让用例变脆。
 * - 壁纸读不到时必须返回空位图而不是崩溃，由窗口层降级到深色背景。
 */
#include <QColor>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageIOHandler>
#include <QImageReader>
#include <QImageWriter>
#include <QPixmap>
#include <QSizeF>
#include <QTemporaryDir>
#include <QtMath>

#include <QtTest/QtTest>

#include "win/system/DesktopWallpaper.hpp"

/**
 * @brief DesktopWallpaper 测试夹具。
 */
class DesktopWallpaperTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 生成棋盘格 PNG 作为后续用例的输入。
     */
    void initTestCase();

    /**
     * @brief 等比铺满后位图的逻辑尺寸必须等于请求尺寸（含分数像素比）。
     */
    void renderWallpaper_coverFillsLogicalSize();

    /**
     * @brief 铺满必须是「裁切」而不是「拉伸」：色带源图裁完只剩中间那条色带。
     */
    void renderWallpaper_coverCropsInsteadOfStretching();

    /**
     * @brief 模糊强度 0 与 100 的输出像素不同，且尺寸不变。
     */
    void renderWallpaper_blurChangesPixels();

    /**
     * @brief 模糊强度越界时按边界钳制：-50 等价 0，500 等价 100。
     */
    void renderWallpaper_blurStrengthClamped();

    /**
     * @brief 带 EXIF 旋转的 JPEG 渲染结果必须与「先旋转好的 PNG」一致（方向对、没压扁）。
     */
    void renderWallpaper_exifRotationMatchesPreRotatedImage();

    /**
     * @brief 非法输入返回空位图且不崩。
     */
    void renderWallpaper_invalidInputReturnsNull();

    /**
     * @brief 系统壁纸路径要么为空，要么指向真实文件。
     */
    void systemWallpaperPath_returnsExistingFileOrEmpty();

    /**
     * @brief 无效窗口句柄必须安全返回 false。
     */
    void setWindowBlurBehind_invalidHandleReturnsFalse();

private:
    /**
     * @brief 生成棋盘格测试图。
     * @param width 宽度（像素）。
     * @param height 高度（像素）。
     * @return 黑白相间的图像，模糊后必然与原始像素不同。
     */
    QImage makeCheckerImage(qint32 width, qint32 height) const;

    /**
     * @brief 生成三条竖色带（红 / 绿 / 蓝）的测试图。
     * @param width 宽度（像素），均分成三条。
     * @param height 高度（像素）。
     * @return 左红、中绿、右蓝的图像，用于区分「裁切」与「拉伸」。
     */
    QImage makeBandedImage(qint32 width, qint32 height) const;

    QTemporaryDir m_tempDir;  ///< 临时目录，析构时自动清理
    QString m_pngPath;        ///< 生成的壁纸文件路径
    QString m_bandPngPath;    ///< 生成的三色带壁纸路径
};

QImage DesktopWallpaperTest::makeCheckerImage(qint32 width, qint32 height) const
{
    QImage image(width, height, QImage::Format_RGB32);
    constexpr qint32 kCell = 8;
    for (qint32 y = 0; y < height; ++y)
    {
        for (qint32 x = 0; x < width; ++x)
        {
            const bool dark = ((x / kCell) + (y / kCell)) % 2 == 0;
            image.setPixelColor(x, y, dark ? QColor(20, 20, 24) : QColor(235, 235, 240));
        }
    }
    return image;
}

/**
 * @brief 写一张带 EXIF「方向 6（显示时旋转 90°）」的 JPEG。
 * @param path 目标文件路径。
 * @param image 源图（不带方向）。
 * @return 写入成功返回 true。
 * @note Qt 的 JPEG 写入器不会落 EXIF 方向标签（`setTransformation()` 被忽略），
 *       这里在 SOI 之后手工插入一个最小 APP1/EXIF 段：TIFF 头 + IFD0 单条
 *       Orientation=6。这样用例才能真的覆盖 renderWallpaper 的 EXIF 处理分支。
 */
bool writeJpegWithOrientation6(const QString& path, const QImage& image)
{
    if (!image.save(path, "JPEG", 95))
    {
        return false;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }
    const QByteArray jpeg = file.readAll();
    file.close();
    if (jpeg.size() < 2 || static_cast<quint8>(jpeg.at(0)) != 0xFF ||
        static_cast<quint8>(jpeg.at(1)) != 0xD8)
    {
        return false;
    }

    // APP1 负载：Exif 标识 + 小端 TIFF 头 + IFD0（1 项：0x0112 Orientation = 6）
    QByteArray body;
    body.append("Exif", 4);
    body.append('\0');
    body.append('\0');
    body.append("II", 2);
    body.append("\x2A\x00", 2);          // TIFF 魔数
    body.append("\x08\x00\x00\x00", 4);  // IFD0 偏移
    body.append("\x01\x00", 2);          // 条目数 = 1
    body.append("\x12\x01", 2);          // 标签 0x0112 = Orientation
    body.append("\x03\x00", 2);          // 类型 SHORT
    body.append("\x01\x00\x00\x00", 4);  // 数量 1
    body.append("\x06\x00\x00\x00", 4);  // 值 6 = 旋转 90°
    body.append("\x00\x00\x00\x00", 4);  // 没有下一个 IFD

    QByteArray app1;
    app1.append(static_cast<char>(0xFF));
    app1.append(static_cast<char>(0xE1));
    const quint16 segmentLength = static_cast<quint16>(body.size() + 2);
    app1.append(static_cast<char>((segmentLength >> 8) & 0xFF));
    app1.append(static_cast<char>(segmentLength & 0xFF));
    app1.append(body);

    const QByteArray patched = jpeg.left(2) + app1 + jpeg.mid(2);
    QFile output(path);
    if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    const bool written = output.write(patched) == patched.size();
    output.close();
    return written;
}

QImage DesktopWallpaperTest::makeBandedImage(qint32 width, qint32 height) const
{
    QImage image(width, height, QImage::Format_RGB32);
    const qint32 band = width / 3;
    for (qint32 y = 0; y < height; ++y)
    {
        for (qint32 x = 0; x < width; ++x)
        {
            // 左 / 中 / 右三条纯色带：裁切后只会剩中间那条，拉伸则会三条都出现
            const QColor color = x < band       ? QColor(200, 0, 0)
                                 : x < band * 2 ? QColor(0, 200, 0)
                                                : QColor(0, 0, 200);
            image.setPixelColor(x, y, color);
        }
    }
    return image;
}

void DesktopWallpaperTest::initTestCase()
{
    QVERIFY2(m_tempDir.isValid(), "temporary directory is not available");
    m_pngPath = m_tempDir.filePath(QStringLiteral("wallpaper.png"));
    // PNG 编解码是 QtGui 内置能力，不依赖 imageformats 插件，因此无头环境也能生成与读取
    QVERIFY2(makeCheckerImage(800, 600).save(m_pngPath, "PNG"), "failed to write test wallpaper");

    m_bandPngPath = m_tempDir.filePath(QStringLiteral("bands.png"));
    QVERIFY2(makeBandedImage(900, 300).save(m_bandPngPath, "PNG"),
             "failed to write band wallpaper");
}

void DesktopWallpaperTest::renderWallpaper_coverFillsLogicalSize()
{
    const QSize logical(320, 200);
    const QPixmap pixmap = my_dock::win::renderWallpaper(m_pngPath, logical, 1.0, 0);
    QVERIFY(!pixmap.isNull());
    QCOMPARE(pixmap.deviceIndependentSize(), QSizeF(logical));

    // 分数像素比：物理像素用 qCeil 放大，逻辑尺寸仍必须精确等于请求值，
    // 否则绘制侧会在右/下留出一条没贴图的暗边
    const QPixmap hidpi = my_dock::win::renderWallpaper(m_pngPath, QSize(160, 100), 1.25, 0);
    QVERIFY(!hidpi.isNull());
    QCOMPARE(hidpi.deviceIndependentSize(), QSizeF(QSize(160, 100)));
    QCOMPARE(hidpi.width(), qCeil(160.0 * 1.25));
}

void DesktopWallpaperTest::renderWallpaper_coverCropsInsteadOfStretching()
{
    // 源图 900×300（3:1），目标 200×200：铺满后横向被裁掉两侧，结果应该只剩中间绿色带。
    // 如果实现成了拉伸，输出里会同时出现红 / 绿 / 蓝三条
    const QSize logical(200, 200);
    const QPixmap pixmap = my_dock::win::renderWallpaper(m_bandPngPath, logical, 1.0, 0);
    QVERIFY(!pixmap.isNull());
    QCOMPARE(pixmap.deviceIndependentSize(), QSizeF(logical));

    const QImage image = pixmap.toImage();
    QCOMPARE(image.size(), QSize(200, 200));
    // 取 5%、50%、95% 三个横向位置：都在裁切后的中间色带内，必须是绿色
    for (const qreal ratio : {0.05, 0.5, 0.95})
    {
        const qint32 x = qRound(static_cast<qreal>(image.width() - 1) * ratio);
        const QColor color = image.pixelColor(x, image.height() / 2);
        const QString message = QStringLiteral("ratio %1 -> rgb(%2, %3, %4)")
                                    .arg(ratio)
                                    .arg(color.red())
                                    .arg(color.green())
                                    .arg(color.blue());
        QVERIFY2(color.green() > 150 && color.red() < 80 && color.blue() < 80, qPrintable(message));
    }
}

void DesktopWallpaperTest::renderWallpaper_blurStrengthClamped()
{
    const QSize logical(160, 100);
    // 越界值必须按边界钳制：-50 与 0 等价、500 与 100 等价（像素级完全相同）
    const QPixmap zero = my_dock::win::renderWallpaper(m_pngPath, logical, 1.0, 0);
    const QPixmap negative = my_dock::win::renderWallpaper(m_pngPath, logical, 1.0, -50);
    const QPixmap hundred = my_dock::win::renderWallpaper(m_pngPath, logical, 1.0, 100);
    const QPixmap oversized = my_dock::win::renderWallpaper(m_pngPath, logical, 1.0, 500);
    QVERIFY(!zero.isNull());
    QVERIFY(!negative.isNull());
    QVERIFY(!hundred.isNull());
    QVERIFY(!oversized.isNull());

    QVERIFY2(negative.toImage() == zero.toImage(), "blur -50 was not clamped to 0");
    QVERIFY2(oversized.toImage() == hundred.toImage(), "blur 500 was not clamped to 100");
    QVERIFY2(zero.toImage() != hundred.toImage(), "blur 100 produced identical pixels as 0");
}

void DesktopWallpaperTest::renderWallpaper_blurChangesPixels()
{
    const QSize logical(160, 100);
    const QPixmap sharp = my_dock::win::renderWallpaper(m_pngPath, logical, 1.0, 0);
    const QPixmap blurred = my_dock::win::renderWallpaper(m_pngPath, logical, 1.0, 100);
    QVERIFY(!sharp.isNull());
    QVERIFY(!blurred.isNull());

    // 模糊只改变像素，不改变尺寸（绘制侧按逻辑尺寸贴图）
    QCOMPARE(blurred.size(), sharp.size());
    QVERIFY2(sharp.toImage() != blurred.toImage(), "blur strength 100 produced identical pixels");
}

void DesktopWallpaperTest::renderWallpaper_invalidInputReturnsNull()
{
    // 路径为空、文件不存在、目标尺寸为空、像素比非法：一律空位图，由调用方降级
    QVERIFY(my_dock::win::renderWallpaper(QString(), QSize(100, 100), 1.0, 0).isNull());
    QVERIFY(my_dock::win::renderWallpaper(m_tempDir.filePath(QStringLiteral("missing.png")),
                                          QSize(100, 100), 1.0, 0)
                .isNull());
    QVERIFY(my_dock::win::renderWallpaper(m_pngPath, QSize(), 1.0, 0).isNull());
    QVERIFY(my_dock::win::renderWallpaper(m_pngPath, QSize(100, 100), 0.0, 0).isNull());
}

void DesktopWallpaperTest::systemWallpaperPath_returnsExistingFileOrEmpty()
{
    // 没有壁纸时返回空串；有壁纸时必须指向真实文件（不能返回已失效的历史路径）
    const QString path = my_dock::win::systemWallpaperPath();
    QVERIFY2(path.isEmpty() || QFileInfo(path).isFile(), qPrintable(path));
}

void DesktopWallpaperTest::setWindowBlurBehind_invalidHandleReturnsFalse()
{
    // 句柄为 0 时必须在触达 Win32 之前就返回 false，不能崩、不能弹窗
    QVERIFY(!my_dock::win::setWindowBlurBehind(0, true));
    QVERIFY(!my_dock::win::setWindowBlurBehind(0, false));
}

void DesktopWallpaperTest::renderWallpaper_exifRotationMatchesPreRotatedImage()
{
    // 带 EXIF 方向的 JPEG 需要 qjpeg 插件（imageformats 目录随产物部署）；
    // 插件缺失时 QImageWriter 写不出 EXIF，用例没有意义
    if (!QImageWriter::supportedImageFormats().contains("jpeg"))
    {
        QSKIP("jpeg image plugin not available; EXIF orientation cannot be written");
    }

    const QImage wide = makeBandedImage(400, 200);  // 横向三条色带
    const QString jpegPath = m_tempDir.filePath(QStringLiteral("rotated.jpg"));
    QVERIFY2(writeJpegWithOrientation6(jpegPath, wide), "failed to write EXIF-rotated jpeg");

    // 写完先确认方向标签真的进去了，否则后续断言没有意义
    QImageReader probe(jpegPath);
    if (!probe.transformation().testFlag(QImageIOHandler::TransformationRotate90))
    {
        QSKIP("EXIF orientation tag was not readable back from the jpeg");
    }

    // 参考图：让 Qt 自己按 EXIF 转正，再存成不带方向信息的 PNG。
    // 这样「正确结果」由 Qt 的解码器定义，用例不需要猜旋转方向
    QImageReader orientedReader(jpegPath);
    orientedReader.setAutoTransform(true);
    const QImage oriented = orientedReader.read();
    QVERIFY(!oriented.isNull());
    // 源图 400×200，转 90° 后必然是 200×400：方向生效且没有被压扁
    QCOMPARE(oriented.size(), QSize(200, 400));
    const QString referencePath = m_tempDir.filePath(QStringLiteral("rotated-reference.png"));
    QVERIFY2(oriented.save(referencePath, "PNG"), "failed to write reference image");

    // 两条输入渲染到同一个方形目标：若 EXIF 图被按旋转前宽高缩放（就会非等比压扁），
    // 分区平均颜色会明显对不上
    const QSize logical(200, 200);
    const QPixmap fromJpeg = my_dock::win::renderWallpaper(jpegPath, logical, 1.0, 0);
    const QPixmap fromReference = my_dock::win::renderWallpaper(referencePath, logical, 1.0, 0);
    QVERIFY(!fromJpeg.isNull());
    QVERIFY(!fromReference.isNull());
    QCOMPARE(fromJpeg.deviceIndependentSize(), QSizeF(logical));

    const QImage jpegImage = fromJpeg.toImage();
    const QImage referenceImage = fromReference.toImage();
    QCOMPARE(jpegImage.size(), referenceImage.size());

    // 按上 / 中 / 下三段比较平均色：方向错了或比例被压扁，至少一段会明显不同
    const qint32 bandHeight = jpegImage.height() / 3;
    for (qint32 band = 0; band < 3; ++band)
    {
        qint64 jpegR = 0, jpegG = 0, jpegB = 0;
        qint64 refR = 0, refG = 0, refB = 0;
        qint32 samples = 0;
        for (qint32 y = band * bandHeight; y < (band + 1) * bandHeight; ++y)
        {
            for (qint32 x = 0; x < jpegImage.width(); ++x)
            {
                const QColor jpegColor = jpegImage.pixelColor(x, y);
                const QColor refColor = referenceImage.pixelColor(x, y);
                jpegR += jpegColor.red();
                jpegG += jpegColor.green();
                jpegB += jpegColor.blue();
                refR += refColor.red();
                refG += refColor.green();
                refB += refColor.blue();
                ++samples;
            }
        }
        QVERIFY(samples > 0);
        const qreal diffR = qAbs(static_cast<qreal>(jpegR - refR) / samples);
        const qreal diffG = qAbs(static_cast<qreal>(jpegG - refG) / samples);
        const qreal diffB = qAbs(static_cast<qreal>(jpegB - refB) / samples);
        // JPEG 有损 + 边缘噪声，阈值放到 40；压扁造成的偏差是整段颜色错位，远超该值
        const QString message = QStringLiteral("band %1 avg diff rgb(%2, %3, %4)")
                                    .arg(band)
                                    .arg(diffR, 0, 'f', 1)
                                    .arg(diffG, 0, 'f', 1)
                                    .arg(diffB, 0, 'f', 1);
        QVERIFY2(diffR < 40.0 && diffG < 40.0 && diffB < 40.0, qPrintable(message));
    }
}

QTEST_MAIN(DesktopWallpaperTest)

#include "tst_desktopwallpaper.moc"
