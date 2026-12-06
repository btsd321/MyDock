/**
 * @file   tst_videodecoder.cpp
 * @brief  VideoDecoder 单元测试：打开校验、源尺寸、cover 裁切、输出格式、时间戳、循环与关闭。
 *
 * @details
 * 样本 data/cover_pattern_64x48_15fps.mp4（mpeg4，64x48，15 fps，15 帧，1 秒）的画面由五个色块组成
 * （源像素坐标）：
 * - 左竖条 x 0..16 红，右竖条 x 48..64 蓝；
 * - 中间 x 16..48：y 0..12 黄，y 12..36 绿，y 36..48 品红。
 * 分界线都在偶数坐标上，4:2:0 色度按整像素切开；断言只采样离分界线至少 2 个源像素的位置，
 * 每通道容差 ±24（有损编码与 YUV→RGB 转换的误差）。
 * data/audio_only.m4a 只有 AAC 音轨，用来验证「没有视频流」被拒绝。
 *
 * @note
 * - 用例统一关掉硬解，结果与机器的显卡无关；硬解回退单独一个用例覆盖。
 * - 真实 4K 样本的性能用例默认跳过，设置环境变量 MYDOCK_WE_SAMPLE_VIDEO 为视频路径时才运行。
 */
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>
#include <QtGlobal>
#include <optional>

#include "wallpaper/media/VideoDecoder.hpp"

using my_dock::wallpaper::media::DecodedFrame;
using my_dock::wallpaper::media::softwareDecodeThreads;
using my_dock::wallpaper::media::VideoDecoder;

namespace
{
/// 样本帧数：15 fps × 1 秒。
constexpr qint32 kSampleFrames = 15;

/// 每通道颜色容差。
constexpr qint32 kColorTolerance = 24;

/// 性能用例每种目标尺寸取的帧数。
constexpr qint32 kBenchmarkFrames = 120;

/// 样本里出现的颜色（按解码后的实测值取整）。
struct Rgb
{
    qint32 r;  ///< 红
    qint32 g;  ///< 绿
    qint32 b;  ///< 蓝
};

constexpr Rgb kRed{255, 0, 0};        ///< 左竖条
constexpr Rgb kBlue{0, 0, 255};       ///< 右竖条
constexpr Rgb kYellow{255, 255, 0};   ///< 中间上方
constexpr Rgb kGreen{0, 128, 0};      ///< 中心
constexpr Rgb kMagenta{255, 0, 255};  ///< 中间下方

/**
 * @brief 判断像素是否接近指定颜色。
 * @param pixel 像素值。
 * @param color 期望颜色。
 * @return 三个通道都在容差内返回 true。
 */
bool isNear(QRgb pixel, const Rgb& color)
{
    return qAbs(qRed(pixel) - color.r) <= kColorTolerance &&
           qAbs(qGreen(pixel) - color.g) <= kColorTolerance &&
           qAbs(qBlue(pixel) - color.b) <= kColorTolerance;
}

/**
 * @brief 统计图像里接近指定颜色的像素数。
 * @param image 待检查图像。
 * @param color 颜色。
 * @return 像素个数。
 */
qint64 countNear(const QImage& image, const Rgb& color)
{
    qint64 count = 0;
    for (qint32 y = 0; y < image.height(); ++y)
    {
        for (qint32 x = 0; x < image.width(); ++x)
        {
            if (isNear(image.pixel(x, y), color))
            {
                ++count;
            }
        }
    }
    return count;
}

/**
 * @brief 生成软解打开参数。
 * @param target 输出尺寸。
 * @param loop 是否循环。
 * @return 打开参数。
 */
VideoDecoder::Options softwareOptions(const QSize& target, bool loop = true)
{
    VideoDecoder::Options options;
    options.targetSize = target;
    options.preferHardware = false;
    options.loop = loop;
    return options;
}

/**
 * @brief 色块样本的路径。
 * @return 源码目录下的绝对路径；找不到时为空。
 */
QString patternPath()
{
    return QFINDTESTDATA("data/cover_pattern_64x48_15fps.mp4");
}
}  // namespace

/**
 * @brief VideoDecoder 测试夹具。
 */
class VideoDecoderTest : public QObject
{
    Q_OBJECT

private slots:
    void open_pattern_reportsSourceSize();
    void open_missingFile_failsWithError();
    void open_emptyFile_failsWithError();
    void open_textFile_failsWithError();
    void open_audioOnly_failsWithError();
    void open_emptyTargetSize_fails();
    void frame_sameAspect_keepsAllBlocks();
    void frame_widerTarget_cropsTopAndBottom();
    void frame_tallerTarget_cropsLeftAndRight();
    void frame_isOpaquePremultiplied();
    void setTargetSize_changesOutputSize();
    void timestamps_increaseWithinPass();
    void endOfFile_loopsBackToFirstFrame();
    void endOfFile_withoutLoop_returnsNullopt();
    void close_resetsState();
    void open_twice_reopensCleanly();
    void preferHardware_fallsBackAndDecodes();
    void softwareThreads_followSourceSize();
    void moveConstruct_keepsOpenState();
    void realSample_gpuMatchesSoftware();
    void realSample_benchmark();
    void advance_thenTakePending_matchesNextFrame();
    void advance_withoutTake_dropsFramesButAdvancesPosition();
    void takePending_withoutAdvance_fails();
    void advance_pastEndWithoutLoop_returnsFalse();
};

void VideoDecoderTest::open_pattern_reportsSourceSize()
{
    const QString path = patternPath();
    QVERIFY(!path.isEmpty());
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(path, softwareOptions(QSize(64, 48)), &error), qPrintable(error));
    QVERIFY(decoder.isOpen());
    QCOMPARE(decoder.sourceSize(), QSize(64, 48));
}

void VideoDecoderTest::open_missingFile_failsWithError()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY(!decoder.open(QStringLiteral("C:/does/not/exist/none.mp4"),
                          softwareOptions(QSize(64, 48)), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!decoder.isOpen());
    // error 传 nullptr 也不能崩
    QVERIFY(!decoder.open(QStringLiteral("C:/does/not/exist/none.mp4"),
                          softwareOptions(QSize(64, 48)), nullptr));
}

void VideoDecoderTest::open_emptyFile_failsWithError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("empty.mp4"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    VideoDecoder decoder;
    QString error;
    QVERIFY(!decoder.open(path, softwareOptions(QSize(64, 48)), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!decoder.isOpen());
}

void VideoDecoderTest::open_textFile_failsWithError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("not-a-video.mp4"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QByteArrayLiteral("this is plain text, not a video container\n").repeated(64));
    file.close();
    VideoDecoder decoder;
    QString error;
    QVERIFY(!decoder.open(path, softwareOptions(QSize(64, 48)), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!decoder.isOpen());
}

void VideoDecoderTest::open_audioOnly_failsWithError()
{
    const QString path = QFINDTESTDATA("data/audio_only.m4a");
    QVERIFY(!path.isEmpty());
    VideoDecoder decoder;
    QString error;
    QVERIFY(!decoder.open(path, softwareOptions(QSize(64, 48)), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!decoder.isOpen());
    QVERIFY(decoder.sourceSize().isEmpty());
}

void VideoDecoderTest::open_emptyTargetSize_fails()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY(!decoder.open(patternPath(), softwareOptions(QSize()), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!decoder.isOpen());
}

void VideoDecoderTest::frame_sameAspect_keepsAllBlocks()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(64, 48)), &error),
             qPrintable(error));
    const std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    const QImage& image = frame->image;
    QCOMPARE(image.size(), QSize(64, 48));
    QVERIFY(isNear(image.pixel(8, 24), kRed));
    QVERIFY(isNear(image.pixel(56, 24), kBlue));
    QVERIFY(isNear(image.pixel(32, 6), kYellow));
    QVERIFY(isNear(image.pixel(32, 24), kGreen));
    QVERIFY(isNear(image.pixel(32, 42), kMagenta));
}

void VideoDecoderTest::frame_widerTarget_cropsTopAndBottom()
{
    // 64x24 比源更宽：保留源 y 12..36，黄与品红被裁掉
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(64, 24)), &error),
             qPrintable(error));
    const std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    const QImage& image = frame->image;
    QCOMPARE(image.size(), QSize(64, 24));
    QVERIFY(isNear(image.pixel(8, 12), kRed));
    QVERIFY(isNear(image.pixel(56, 12), kBlue));
    QVERIFY(isNear(image.pixel(32, 12), kGreen));
    QCOMPARE(countNear(image, kYellow), qint64{0});
    QCOMPARE(countNear(image, kMagenta), qint64{0});
}

void VideoDecoderTest::frame_tallerTarget_cropsLeftAndRight()
{
    // 24x48 比源更高：保留源 x 20..44，红与蓝被裁掉
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(24, 48)), &error),
             qPrintable(error));
    const std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    const QImage& image = frame->image;
    QCOMPARE(image.size(), QSize(24, 48));
    QVERIFY(isNear(image.pixel(12, 6), kYellow));
    QVERIFY(isNear(image.pixel(12, 24), kGreen));
    QVERIFY(isNear(image.pixel(12, 42), kMagenta));
    QCOMPARE(countNear(image, kRed), qint64{0});
    QCOMPARE(countNear(image, kBlue), qint64{0});
}

void VideoDecoderTest::frame_isOpaquePremultiplied()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(40, 30)), &error),
             qPrintable(error));
    const std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    const QImage& image = frame->image;
    QCOMPARE(image.format(), QImage::Format_ARGB32_Premultiplied);
    for (qint32 y = 0; y < image.height(); ++y)
    {
        for (qint32 x = 0; x < image.width(); ++x)
        {
            QCOMPARE(qAlpha(image.pixel(x, y)), 255);
        }
    }
}

void VideoDecoderTest::setTargetSize_changesOutputSize()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(64, 48)), &error),
             qPrintable(error));
    std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QCOMPARE(frame->image.size(), QSize(64, 48));

    decoder.setTargetSize(QSize(24, 48));
    frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QCOMPARE(frame->image.size(), QSize(24, 48));
    QCOMPARE(countNear(frame->image, kRed), qint64{0});

    // 空尺寸被忽略，保持上一个尺寸
    decoder.setTargetSize(QSize());
    frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QCOMPARE(frame->image.size(), QSize(24, 48));
}

void VideoDecoderTest::timestamps_increaseWithinPass()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(32, 24)), &error),
             qPrintable(error));
    qint64 previous = -1;
    for (qint32 i = 0; i < kSampleFrames; ++i)
    {
        const std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
        QVERIFY2(frame.has_value(), qPrintable(error));
        if (i == 0)
        {
            QCOMPARE(frame->timestampMs, qint64{0});
        }
        QVERIFY2(
            frame->timestampMs > previous,
            qPrintable(
                QStringLiteral("frame %1: %2 <= %3").arg(i).arg(frame->timestampMs).arg(previous)));
        // 15 fps：每帧约 67 ms
        QVERIFY(frame->durationMs >= 60 && frame->durationMs <= 72);
        QVERIFY(!frame->loopRestarted);
        previous = frame->timestampMs;
    }
    // 最后一帧约在 14 × 66.7 ≈ 933 ms
    QVERIFY(previous >= 900 && previous <= 960);
}

void VideoDecoderTest::endOfFile_loopsBackToFirstFrame()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(64, 48)), &error),
             qPrintable(error));
    for (qint32 i = 0; i < kSampleFrames; ++i)
    {
        QVERIFY2(decoder.nextFrame(&error).has_value(), qPrintable(error));
    }
    // 跑两遍，确认可以反复回卷
    for (qint32 pass = 0; pass < 2; ++pass)
    {
        const std::optional<DecodedFrame> first = decoder.nextFrame(&error);
        QVERIFY2(first.has_value(), qPrintable(error));
        QVERIFY(first->loopRestarted);
        QCOMPARE(first->timestampMs, qint64{0});
        QVERIFY(isNear(first->image.pixel(32, 24), kGreen));
        for (qint32 i = 1; i < kSampleFrames; ++i)
        {
            const std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
            QVERIFY2(frame.has_value(), qPrintable(error));
            QVERIFY(!frame->loopRestarted);
        }
    }
}

void VideoDecoderTest::endOfFile_withoutLoop_returnsNullopt()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(64, 48), false), &error),
             qPrintable(error));
    for (qint32 i = 0; i < kSampleFrames; ++i)
    {
        QVERIFY2(decoder.nextFrame(&error).has_value(), qPrintable(error));
    }
    error.clear();
    QVERIFY(!decoder.nextFrame(&error).has_value());
    // 正常播完不是错误
    QVERIFY(error.isEmpty());
    QVERIFY(!decoder.nextFrame(&error).has_value());
}

void VideoDecoderTest::close_resetsState()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(64, 48)), &error),
             qPrintable(error));
    QVERIFY(decoder.nextFrame(&error).has_value());
    decoder.close();
    QVERIFY(!decoder.isOpen());
    QVERIFY(decoder.sourceSize().isEmpty());
    error.clear();
    QVERIFY(!decoder.nextFrame(&error).has_value());
    QVERIFY(!error.isEmpty());
    // 重复 close 无副作用
    decoder.close();
    QVERIFY(!decoder.isOpen());
}

void VideoDecoderTest::open_twice_reopensCleanly()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(64, 48)), &error),
             qPrintable(error));
    for (qint32 i = 0; i < 5; ++i)
    {
        QVERIFY(decoder.nextFrame(&error).has_value());
    }
    // 再次 open 先关掉上一个文件，从头开始
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(24, 48)), &error),
             qPrintable(error));
    QVERIFY(decoder.isOpen());
    const std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QCOMPARE(frame->timestampMs, qint64{0});
    QCOMPARE(frame->image.size(), QSize(24, 48));

    // 打开失败后不残留上一个文件的状态
    QVERIFY(!decoder.open(QFINDTESTDATA("data/audio_only.m4a"), softwareOptions(QSize(64, 48)),
                          &error));
    QVERIFY(!decoder.isOpen());
    QVERIFY(decoder.sourceSize().isEmpty());
}

void VideoDecoderTest::preferHardware_fallsBackAndDecodes()
{
    // mpeg4 没有 D3D11VA 硬解配置，或者机器没有可用设备：都必须静默走软解
    VideoDecoder decoder;
    VideoDecoder::Options options = softwareOptions(QSize(64, 48));
    options.preferHardware = true;
    QString error;
    QVERIFY2(decoder.open(patternPath(), options, &error), qPrintable(error));
    const std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY(isNear(frame->image.pixel(32, 24), kGreen));
    // mpeg4 没有 d3d11va 配置：必须落到软解，而不是硬解半途失败
    QVERIFY(!decoder.hardwareActive());
}

void VideoDecoderTest::softwareThreads_followSourceSize()
{
    // 线程数按源分辨率封顶：4K 用得上多线程，小分辨率不该占满核心
    const qint32 uhd = softwareDecodeThreads(QSize(3840, 2160));
    QVERIFY2(uhd >= 4 && uhd <= 8, qPrintable(QString::number(uhd)));
    const qint32 hd = softwareDecodeThreads(QSize(1920, 1080));
    QVERIFY2(hd >= 2 && hd <= 4, qPrintable(QString::number(hd)));
    QCOMPARE(softwareDecodeThreads(QSize(640, 480)), qint32{2});
    // 同一台机器上分辨率越高线程数不减
    QVERIFY(uhd >= hd);
}

void VideoDecoderTest::moveConstruct_keepsOpenState()
{
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(patternPath(), softwareOptions(QSize(64, 48)), &error),
             qPrintable(error));
    VideoDecoder moved(std::move(decoder));
    QVERIFY(moved.isOpen());
    QCOMPARE(moved.sourceSize(), QSize(64, 48));
    QVERIFY(moved.nextFrame(&error).has_value());
    // 被移走的实例可以安全调用，并能重新打开
    QVERIFY(!decoder.isOpen());  // NOLINT(bugprone-use-after-move)
    QVERIFY(decoder.open(patternPath(), softwareOptions(QSize(64, 48)), &error));
}

/**
 * @brief 真实样本：硬解 + GPU 缩放与软解的结果应一致。
 * @note 只在设置 MYDOCK_WE_SAMPLE_VIDEO 时运行。机器没有可用硬解时两个解码器都走软解，
 *       用例仍会验证回退路径不报错。
 */
void VideoDecoderTest::realSample_gpuMatchesSoftware()
{
    const QString path = qEnvironmentVariable("MYDOCK_WE_SAMPLE_VIDEO");
    if (path.isEmpty())
    {
        QSKIP("设置 MYDOCK_WE_SAMPLE_VIDEO 为本机视频路径后运行");
    }
    const QSize target(1280, 720);
    VideoDecoder softwareDecoder;
    VideoDecoder hardwareDecoder;
    VideoDecoder::Options options;
    options.targetSize = target;
    options.preferHardware = false;
    QString error;
    QVERIFY2(softwareDecoder.open(path, options, &error), qPrintable(error));
    options.preferHardware = true;
    QVERIFY2(hardwareDecoder.open(path, options, &error), qPrintable(error));
    qInfo().noquote() << "hardware active:" << hardwareDecoder.hardwareActive();

    constexpr qint32 kCompareFrames = 8;
    /// 硬件色彩矩阵与 swscale 有细微差别，按平均绝对误差判定
    constexpr qreal kMaxMeanDifference = 12.0;
    for (qint32 index = 0; index < kCompareFrames; ++index)
    {
        const std::optional<DecodedFrame> reference = softwareDecoder.nextFrame(&error);
        QVERIFY2(reference.has_value(), qPrintable(error));
        const std::optional<DecodedFrame> scaled = hardwareDecoder.nextFrame(&error);
        QVERIFY2(scaled.has_value(), qPrintable(error));
        QCOMPARE(scaled->timestampMs, reference->timestampMs);
        QCOMPARE(scaled->image.size(), reference->image.size());
        QCOMPARE(scaled->image.format(), QImage::Format_ARGB32_Premultiplied);
        QCOMPARE(qAlpha(scaled->image.pixel(0, 0)), 255);

        qint64 difference = 0;
        qint32 samples = 0;
        for (qint32 y = 3; y < target.height(); y += 29)
        {
            for (qint32 x = 5; x < target.width(); x += 31)
            {
                const QRgb expected = reference->image.pixel(x, y);
                const QRgb actual = scaled->image.pixel(x, y);
                difference += qAbs(qRed(actual) - qRed(expected)) +
                              qAbs(qGreen(actual) - qGreen(expected)) +
                              qAbs(qBlue(actual) - qBlue(expected));
                ++samples;
            }
        }
        QVERIFY(samples > 0);
        const qreal mean = static_cast<qreal>(difference) / (3.0 * static_cast<qreal>(samples));
        QVERIFY2(
            mean <= kMaxMeanDifference,
            qPrintable(QStringLiteral("frame %1: 平均通道差 %2").arg(index).arg(mean, 0, 'f', 2)));
    }
}

/**
 * @brief 真实样本的性能基准。
 * @note 只在设置 MYDOCK_WE_SAMPLE_VIDEO 时运行，结果只打印不断言。
 */
void VideoDecoderTest::realSample_benchmark()
{
    const QString path = qEnvironmentVariable("MYDOCK_WE_SAMPLE_VIDEO");
    if (path.isEmpty())
    {
        QSKIP("设置 MYDOCK_WE_SAMPLE_VIDEO 为本机视频路径后运行");
    }
    const QList<QSize> targets{QSize(2560, 1440), QSize(240, 135)};
    const QList<bool> hardwareModes{false, true};
    for (const bool hardware : hardwareModes)
    {
        for (const QSize& target : targets)
        {
            VideoDecoder decoder;
            VideoDecoder::Options options;
            options.targetSize = target;
            options.preferHardware = hardware;
            QString error;
            QElapsedTimer openTimer;
            openTimer.start();
            QVERIFY2(decoder.open(path, options, &error), qPrintable(error));
            const qint64 openMs = openTimer.elapsed();
            QVERIFY(!decoder.sourceSize().isEmpty());

            // 第一帧含解码器与缩放上下文的初始化，单独计时
            QElapsedTimer timer;
            timer.start();
            std::optional<DecodedFrame> frame = decoder.nextFrame(&error);
            QVERIFY2(frame.has_value(), qPrintable(error));
            const qint64 firstMs = timer.elapsed();
            QCOMPARE(frame->image.size(), target);
            QCOMPARE(frame->image.format(), QImage::Format_ARGB32_Premultiplied);
            // 两条路径都必须给出不透明画面：预乘合成里 alpha 为 0 等于整幅透明
            QCOMPARE(qAlpha(frame->image.pixel(0, 0)), 255);
            const QString decodePath =
                decoder.hardwareActive() ? QStringLiteral("d3d11va") : QStringLiteral("software");

            timer.restart();
            for (qint32 i = 0; i < kBenchmarkFrames; ++i)
            {
                frame = decoder.nextFrame(&error);
                QVERIFY2(frame.has_value(), qPrintable(error));
                QCOMPARE(frame->image.size(), target);
            }
            const qreal averageMs =
                static_cast<qreal>(timer.nsecsElapsed()) / 1.0e6 / kBenchmarkFrames;
            qInfo().noquote() << QStringLiteral(
                                     "benchmark source=%1x%2 target=%3x%4 preferHardware=%5 "
                                     "path=%6 open=%7ms first=%8ms avg=%9ms/frame over %10 frames")
                                     .arg(decoder.sourceSize().width())
                                     .arg(decoder.sourceSize().height())
                                     .arg(target.width())
                                     .arg(target.height())
                                     .arg(hardware ? QStringLiteral("true")
                                                   : QStringLiteral("false"))
                                     .arg(decodePath)
                                     .arg(openMs)
                                     .arg(firstMs)
                                     .arg(averageMs, 0, 'f', 2)
                                     .arg(kBenchmarkFrames);
        }
    }
}

/**
 * @brief 拆分接口：advance() + takePending() 与 nextFrame() 结果一致。
 */
void VideoDecoderTest::advance_thenTakePending_matchesNextFrame()
{
    const QString path = patternPath();
    VideoDecoder split;
    VideoDecoder single;
    QString error;
    QVERIFY2(split.open(path, softwareOptions(QSize(64, 48)), &error), qPrintable(error));
    QVERIFY2(single.open(path, softwareOptions(QSize(64, 48)), &error), qPrintable(error));

    for (qint32 index = 0; index < kSampleFrames; ++index)
    {
        QVERIFY2(split.advance(&error), qPrintable(error));
        const std::optional<DecodedFrame> splitFrame = split.takePending(&error);
        QVERIFY2(splitFrame.has_value(), qPrintable(error));
        const std::optional<DecodedFrame> singleFrame = single.nextFrame(&error);
        QVERIFY2(singleFrame.has_value(), qPrintable(error));
        QCOMPARE(splitFrame->timestampMs, singleFrame->timestampMs);
        QCOMPARE(splitFrame->durationMs, singleFrame->durationMs);
        QCOMPARE(splitFrame->image.size(), singleFrame->image.size());
        QCOMPARE(splitFrame->image.pixel(8, 24), singleFrame->image.pixel(8, 24));
    }
}

/**
 * @brief 只 advance() 不取图：位置按帧时长推进，画面被丢掉，且不会因为没取图而卡住。
 */
void VideoDecoderTest::advance_withoutTake_dropsFramesButAdvancesPosition()
{
    const QString path = patternPath();
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(path, softwareOptions(QSize(64, 48)), &error), qPrintable(error));

    qint64 totalMs = 0;
    for (qint32 index = 0; index < 3; ++index)
    {
        QVERIFY2(decoder.advance(&error), qPrintable(error));
        QVERIFY(decoder.hasPendingFrame());
        QVERIFY(decoder.pendingDurationMs() > 0);
        totalMs += decoder.pendingDurationMs();
    }
    // 三次推进都没取图：待取帧仍是最后一帧，位置累加了三次时长
    QVERIFY(decoder.hasPendingFrame());
    QVERIFY(totalMs > 0);

    // 取图拿到的是最后一帧，之后待取帧清空
    const std::optional<DecodedFrame> frame = decoder.takePending(&error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY(!decoder.hasPendingFrame());
    // 契约：没有待取帧时 pendingDurationMs() 归零，调用方据此判断「本拍没有帧」
    QCOMPARE(decoder.pendingDurationMs(), qint64{0});
    // 样本 15fps：第三帧的时间戳约 2×66ms
    QVERIFY2(frame->timestampMs >= 100, qPrintable(QString::number(frame->timestampMs)));
}

/**
 * @brief 没 advance() 就取图：返回空并给出原因，不崩。
 */
void VideoDecoderTest::takePending_withoutAdvance_fails()
{
    const QString path = patternPath();
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(path, softwareOptions(QSize(64, 48)), &error), qPrintable(error));
    QVERIFY(!decoder.hasPendingFrame());
    QCOMPARE(decoder.pendingDurationMs(), qint64{0});
    const std::optional<DecodedFrame> frame = decoder.takePending(&error);
    QVERIFY(!frame.has_value());
    QVERIFY(!error.isEmpty());
}

/**
 * @brief 不循环时读完一遍再 advance() 返回 false，`error` 为空（正常的播完）。
 */
void VideoDecoderTest::advance_pastEndWithoutLoop_returnsFalse()
{
    const QString path = patternPath();
    VideoDecoder decoder;
    QString error;
    QVERIFY2(decoder.open(path, softwareOptions(QSize(64, 48), false), &error), qPrintable(error));
    qint32 advanced = 0;
    while (decoder.advance(&error))
    {
        ++advanced;
        QVERIFY(advanced <= kSampleFrames);
    }
    QCOMPARE(advanced, kSampleFrames);
    QVERIFY(error.isEmpty());
}

QTEST_GUILESS_MAIN(VideoDecoderTest)
#include "tst_videodecoder.moc"
