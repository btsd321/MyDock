/**
 * @file   tst_sharedframebuffer.cpp
 * @brief  共享内存帧缓冲（SharedFrameReader / SharedFrameWriter）的单元测试。
 *
 * @details
 * 覆盖：
 * - 同进程内写者发布、读者读取的往返，像素逐字节一致；
 * - 三缓冲下连续发布多帧，读者只拿到最新一帧，之后没有新帧；
 * - 写者线程高频发布、读者线程持续读取时每帧像素一致（不撕裂）且序号单调递增；
 * - 头部被篡改（magic / version / generation / 尺寸 / stride / 像素格式 / 槽大小）时读者拒绝，
 *   恢复后照常读取，全程不按头里的尺寸读内存；
 * - 写者按错误尺寸或代号打开被拒；同名映射不被接管；尺寸超限被拒；
 * - 重建映射（新名字 + generation 加一）后，按旧代号打开新映射失败，旧写者的发布不影响新读者；
 * - ipc 的像素上限与壁纸业务的上限相等。
 *
 * @note 篡改头部要直接写共享内存，用例里用 Win32 打开同名映射；生产代码不暴露这条通道。
 */
#include <QAtomicInt>
#include <QImage>
#include <QRandomGenerator>
#include <QString>
#include <QTest>
#include <QThread>
#include <QtGlobal>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>

#include "ipc/SharedFrameBuffer.hpp"
#include "ipc/SharedFrameLayout.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

using my_dock::ipc::SharedFrameHeader;
using my_dock::ipc::SharedFrameReader;
using my_dock::ipc::SharedFrameWriter;

// ipc 不依赖 wallpaper：两处上限的相等关系由用例断言
static_assert(my_dock::ipc::kSharedFrameMaxPixels == my_dock::wallpaper::kMaxBackdropFramePixels,
              "ipc 帧像素上限必须与壁纸业务上限相等");

namespace
{
/// 用例帧尺寸：小尺寸让多线程用例每秒能跑上千帧。
const QSize kFrameSize(64, 48);

/// 多线程用例写者发布的帧数。
constexpr qint32 kStressFrames = 3000;

/**
 * @brief 生成本次用例独占的映射名。
 * @return `Local\my_dock-fb-test-<随机十六进制>`。
 */
QString uniqueMappingName()
{
    return QStringLiteral("Local\\my_dock-fb-test-%1-%2")
        .arg(QRandomGenerator::system()->generate64(), 16, 16, QLatin1Char('0'))
        .arg(static_cast<qulonglong>(::GetCurrentProcessId()));
}

/**
 * @brief 生成整帧同一像素值的图像。
 * @param size 尺寸。
 * @param value 像素值（ARGB，alpha 固定 0xFF，低 24 位承载序号）。
 * @return 预乘 ARGB32 图像。
 */
QImage uniformFrame(const QSize& size, quint32 value)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(0xFF000000U | (value & 0x00FFFFFFU));
    return image;
}

/**
 * @brief 判断图像是否整帧同一像素值。
 * @param image 图像。
 * @param value 写出第一像素的值。
 * @return 每个像素都相同返回 true。
 */
bool isUniform(const QImage& image, quint32* value)
{
    const auto* first = reinterpret_cast<const quint32*>(image.constScanLine(0));
    *value = first[0];
    for (qint32 row = 0; row < image.height(); ++row)
    {
        const auto* line = reinterpret_cast<const quint32*>(image.constScanLine(row));
        for (qint32 column = 0; column < image.width(); ++column)
        {
            if (line[column] != *value)
            {
                return false;
            }
        }
    }
    return true;
}

/**
 * @brief 用 Win32 直接打开映射头部（只给篡改用例用）。
 */
class RawHeader final
{
public:
    /**
     * @brief 打开映射并只映射头部。
     * @param name 映射名。
     */
    explicit RawHeader(const QString& name)
    {
        const std::wstring wide = name.toStdWString();
        m_handle = ::OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, wide.c_str());
        if (m_handle != nullptr)
        {
            m_view = ::MapViewOfFile(m_handle, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
                                     static_cast<SIZE_T>(my_dock::ipc::kSharedFrameHeaderBytes));
        }
    }

    ~RawHeader()
    {
        if (m_view != nullptr)
        {
            ::UnmapViewOfFile(m_view);
        }
        if (m_handle != nullptr)
        {
            ::CloseHandle(m_handle);
        }
    }

    Q_DISABLE_COPY(RawHeader)

    /// @brief 是否打开成功。
    bool isValid() const
    {
        return m_view != nullptr;
    }

    /// @brief 头部指针。
    SharedFrameHeader* header() const
    {
        return static_cast<SharedFrameHeader*>(m_view);
    }

private:
    HANDLE m_handle{nullptr};  ///< 映射句柄
    void* m_view{nullptr};     ///< 头部视图
};
}  // namespace

/**
 * @brief 共享内存帧缓冲用例。
 */
class SharedFrameBufferTest : public QObject
{
    Q_OBJECT

private slots:
    void roundTrip_pixelsMatch();
    void noFrame_beforePublish();
    void writerSequence_startsAtZeroThenIncrementsAndInherits();
    void tripleBuffer_readerGetsOnlyLatest();
    void concurrentWriter_framesNeverTear();
    void tamperedHeader_rejectedThenRecovers_data();
    void tamperedHeader_rejectedThenRecovers();
    void writerOpen_rejectsMismatch();
    void create_rejectsExistingNameAndOversize();
    void rebuild_oldGenerationInvalid();
    void publish_rejectsWrongSizeAndConvertsFormat();
};

void SharedFrameBufferTest::roundTrip_pixelsMatch()
{
    const QString name = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(name, kFrameSize, 7, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));
    QCOMPARE(reader->mappingName(), name);
    QCOMPARE(reader->frameSize(), kFrameSize);
    QCOMPARE(reader->generation(), 7U);

    std::optional<SharedFrameWriter> writer = SharedFrameWriter::open(name, kFrameSize, 7, &error);
    QVERIFY2(writer.has_value(), qPrintable(error));
    QCOMPARE(writer->frameSize(), kFrameSize);

    // 每个像素不同：能发现行偏移或 stride 算错
    QImage frame(kFrameSize, QImage::Format_ARGB32_Premultiplied);
    for (qint32 y = 0; y < frame.height(); ++y)
    {
        auto* line = reinterpret_cast<quint32*>(frame.scanLine(y));
        for (qint32 x = 0; x < frame.width(); ++x)
        {
            line[x] = 0xFF000000U | (static_cast<quint32>(y) << 8U) | static_cast<quint32>(x);
        }
    }
    QVERIFY(writer->publish(frame));

    const std::optional<QImage> taken = reader->takeLatest();
    QVERIFY(taken.has_value());
    QCOMPARE(taken->size(), kFrameSize);
    QCOMPARE(taken->format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(*taken, frame);
    // 同一帧不重复交出
    QVERIFY(!reader->takeLatest().has_value());
}

void SharedFrameBufferTest::noFrame_beforePublish()
{
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(uniqueMappingName(), kFrameSize, 1, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));
    QVERIFY(!reader->takeLatest().has_value());
}

void SharedFrameBufferTest::writerSequence_startsAtZeroThenIncrementsAndInherits()
{
    // 序号是 `wallpaper.frameReady` 事件的一部分：写端要能报到「刚发布的第几帧」，
    // 重开已有映射时还要接续头里的序号，否则 dock 侧无法判断「是否比已画的更新」
    const QString name = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(name, kFrameSize, 1, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));

    std::optional<SharedFrameWriter> writer = SharedFrameWriter::open(name, kFrameSize, 1, &error);
    QVERIFY2(writer.has_value(), qPrintable(error));
    // 新映射还没发布过帧
    QCOMPARE(writer->sequence(), quint64{0});
    QVERIFY(writer->publish(uniformFrame(kFrameSize, 1)));
    QCOMPARE(writer->sequence(), quint64{1});
    QVERIFY(writer->publish(uniformFrame(kFrameSize, 2)));
    QCOMPARE(writer->sequence(), quint64{2});

    // 同一映射再开一个写端（模拟辅助进程重启后重新打开）：序号从头部继承，不回到 0
    std::optional<SharedFrameWriter> reopened =
        SharedFrameWriter::open(name, kFrameSize, 1, &error);
    QVERIFY2(reopened.has_value(), qPrintable(error));
    QCOMPARE(reopened->sequence(), quint64{2});
    QVERIFY(reopened->publish(uniformFrame(kFrameSize, 3)));
    QCOMPARE(reopened->sequence(), quint64{3});
}

void SharedFrameBufferTest::tripleBuffer_readerGetsOnlyLatest()
{
    const QString name = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(name, kFrameSize, 2, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));
    std::optional<SharedFrameWriter> writer = SharedFrameWriter::open(name, kFrameSize, 2, &error);
    QVERIFY2(writer.has_value(), qPrintable(error));

    for (quint32 index = 1; index <= 5; ++index)
    {
        QVERIFY(writer->publish(uniformFrame(kFrameSize, index)));
    }
    const std::optional<QImage> taken = reader->takeLatest();
    QVERIFY(taken.has_value());
    quint32 value = 0;
    QVERIFY(isUniform(*taken, &value));
    QCOMPARE(value & 0x00FFFFFFU, 5U);
    QVERIFY(!reader->takeLatest().has_value());

    QVERIFY(writer->publish(uniformFrame(kFrameSize, 6)));
    const std::optional<QImage> next = reader->takeLatest();
    QVERIFY(next.has_value());
    QVERIFY(isUniform(*next, &value));
    QCOMPARE(value & 0x00FFFFFFU, 6U);
}

void SharedFrameBufferTest::concurrentWriter_framesNeverTear()
{
    const QString name = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(name, kFrameSize, 3, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));
    std::optional<SharedFrameWriter> writer = SharedFrameWriter::open(name, kFrameSize, 3, &error);
    QVERIFY2(writer.has_value(), qPrintable(error));

    QAtomicInt writerDone(0);
    QAtomicInt publishFailures(0);
    std::unique_ptr<QThread> thread(QThread::create(
        [&writer, &writerDone, &publishFailures]()
        {
            for (quint32 index = 1; index <= static_cast<quint32>(kStressFrames); ++index)
            {
                if (!writer->publish(uniformFrame(kFrameSize, index)))
                {
                    publishFailures.fetchAndAddRelaxed(1);
                }
            }
            writerDone.storeRelease(1);
        }));
    thread->start();

    quint32 lastValue = 0;
    qint32 framesRead = 0;
    qint32 tornFrames = 0;
    qint32 orderViolations = 0;
    // 写者结束后再读一次，保证拿到最后一帧
    bool finalPass = false;
    while (true)
    {
        const bool done = writerDone.loadAcquire() != 0;
        const std::optional<QImage> taken = reader->takeLatest();
        if (taken.has_value())
        {
            ++framesRead;
            quint32 value = 0;
            if (!isUniform(*taken, &value))
            {
                ++tornFrames;
            }
            const quint32 sequence = value & 0x00FFFFFFU;
            if (sequence <= lastValue)
            {
                ++orderViolations;
            }
            lastValue = sequence;
        }
        if (done)
        {
            if (finalPass)
            {
                break;
            }
            finalPass = true;
        }
    }
    QVERIFY(thread->wait(30000));

    QCOMPARE(publishFailures.loadRelaxed(), 0);
    QCOMPARE(tornFrames, 0);
    QCOMPARE(orderViolations, 0);
    QVERIFY(framesRead > 0);
    QCOMPARE(lastValue, static_cast<quint32>(kStressFrames));
}

void SharedFrameBufferTest::tamperedHeader_rejectedThenRecovers_data()
{
    QTest::addColumn<QString>("field");
    QTest::newRow("magic") << QStringLiteral("magic");
    QTest::newRow("version") << QStringLiteral("version");
    QTest::newRow("generation") << QStringLiteral("generation");
    QTest::newRow("pixelFormat") << QStringLiteral("pixelFormat");
    QTest::newRow("width-grow") << QStringLiteral("width");
    QTest::newRow("height-grow") << QStringLiteral("height");
    QTest::newRow("stride") << QStringLiteral("stride");
    QTest::newRow("flags") << QStringLiteral("flags");
    QTest::newRow("slotBytes") << QStringLiteral("slotBytes");
    QTest::newRow("slot-index") << QStringLiteral("slot");
}

void SharedFrameBufferTest::tamperedHeader_rejectedThenRecovers()
{
    QFETCH(QString, field);
    const QString name = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(name, kFrameSize, 4, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));
    std::optional<SharedFrameWriter> writer = SharedFrameWriter::open(name, kFrameSize, 4, &error);
    QVERIFY2(writer.has_value(), qPrintable(error));
    RawHeader raw(name);
    QVERIFY(raw.isValid());
    SharedFrameHeader* header = raw.header();

    QVERIFY(writer->publish(uniformFrame(kFrameSize, 1)));

    // 篡改前备份整段非原子字段，篡改后恢复
    std::array<uchar, offsetof(SharedFrameHeader, published)> backup{};
    std::memcpy(backup.data(), header, backup.size());
    const quint64 publishedBackup = header->published.load();

    if (field == QLatin1String("magic"))
    {
        header->magic ^= 0x1U;
    }
    else if (field == QLatin1String("version"))
    {
        header->version += 1U;
    }
    else if (field == QLatin1String("generation"))
    {
        header->generation += 1U;
    }
    else if (field == QLatin1String("pixelFormat"))
    {
        header->pixelFormat = 99U;
    }
    else if (field == QLatin1String("width"))
    {
        // 放大到远超映射的尺寸：读者若按头里的尺寸读就会越界崩溃
        header->width = 60000U;
    }
    else if (field == QLatin1String("height"))
    {
        header->height = 60000U;
    }
    else if (field == QLatin1String("stride"))
    {
        header->stride = header->stride * 4U;
    }
    else if (field == QLatin1String("flags"))
    {
        header->flags = 1U;
    }
    else if (field == QLatin1String("slotBytes"))
    {
        header->slotBytes = header->slotBytes * 1000U;
    }
    else
    {
        // 槽号 3 不存在：写成序号很大、槽号 3 的发布字
        header->published.store(my_dock::ipc::makePublished(1000, 3U));
    }

    QVERIFY2(!reader->takeLatest().has_value(), qPrintable(field));
    // 篡改后的写者打开同样被拒（槽号篡改不影响头部校验，跳过）
    if (field != QLatin1String("slot"))
    {
        QVERIFY(!SharedFrameWriter::open(name, kFrameSize, 4, nullptr).has_value());
    }

    std::memcpy(header, backup.data(), backup.size());
    header->published.store(publishedBackup);
    const std::optional<QImage> recovered = reader->takeLatest();
    QVERIFY2(recovered.has_value(), qPrintable(field));
    quint32 value = 0;
    QVERIFY(isUniform(*recovered, &value));
    QCOMPARE(value & 0x00FFFFFFU, 1U);
}

void SharedFrameBufferTest::writerOpen_rejectsMismatch()
{
    const QString name = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(name, kFrameSize, 5, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));

    QVERIFY(!SharedFrameWriter::open(name, kFrameSize, 6, &error).has_value());
    QVERIFY(!error.isEmpty());
    // 期望更大：节区不够大，映射直接失败
    QVERIFY(!SharedFrameWriter::open(name, QSize(640, 480), 5, &error).has_value());
    // 期望更小：头部尺寸不符
    QVERIFY(!SharedFrameWriter::open(name, QSize(32, 24), 5, &error).has_value());
    QVERIFY(!SharedFrameWriter::open(uniqueMappingName(), kFrameSize, 5, &error).has_value());
    QVERIFY(!SharedFrameWriter::open(QString(), kFrameSize, 5, &error).has_value());
    QVERIFY(!SharedFrameWriter::open(name, QSize(), 5, &error).has_value());
    QVERIFY(SharedFrameWriter::open(name, kFrameSize, 5, &error).has_value());
}

void SharedFrameBufferTest::create_rejectsExistingNameAndOversize()
{
    const QString name = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> first = SharedFrameReader::create(name, kFrameSize, 1, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    QVERIFY(!SharedFrameReader::create(name, kFrameSize, 1, &error).has_value());
    QVERIFY(!error.isEmpty());

    QVERIFY(
        !SharedFrameReader::create(uniqueMappingName(), QSize(7681, 4320), 1, &error).has_value());
    QVERIFY(!SharedFrameReader::create(uniqueMappingName(), QSize(0, 10), 1, &error).has_value());
    QVERIFY(!SharedFrameReader::create(QString(), kFrameSize, 1, &error).has_value());
}

void SharedFrameBufferTest::rebuild_oldGenerationInvalid()
{
    const QString firstName = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(firstName, kFrameSize, 10, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));
    std::optional<SharedFrameWriter> oldWriter =
        SharedFrameWriter::open(firstName, kFrameSize, 10, &error);
    QVERIFY2(oldWriter.has_value(), qPrintable(error));
    QVERIFY(oldWriter->publish(uniformFrame(kFrameSize, 1)));
    QVERIFY(reader->takeLatest().has_value());

    // 重建：新名字、新尺寸、代号加一；旧读者释放
    const QSize newSize(80, 60);
    const QString secondName = uniqueMappingName();
    reader = SharedFrameReader::create(secondName, newSize, 11, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));

    // 按旧代号或旧尺寸打开新映射失败
    QVERIFY(!SharedFrameWriter::open(secondName, newSize, 10, &error).has_value());
    QVERIFY(!SharedFrameWriter::open(secondName, kFrameSize, 11, &error).has_value());

    // 旧写者还握着旧映射：它的发布与新读者无关
    QVERIFY(oldWriter->publish(uniformFrame(kFrameSize, 2)));
    QVERIFY(!reader->takeLatest().has_value());

    std::optional<SharedFrameWriter> newWriter =
        SharedFrameWriter::open(secondName, newSize, 11, &error);
    QVERIFY2(newWriter.has_value(), qPrintable(error));
    QVERIFY(newWriter->publish(uniformFrame(newSize, 3)));
    const std::optional<QImage> taken = reader->takeLatest();
    QVERIFY(taken.has_value());
    QCOMPARE(taken->size(), newSize);

    // 旧写者释放后旧名字不再存在
    oldWriter.reset();
    QVERIFY(!SharedFrameWriter::open(firstName, kFrameSize, 10, &error).has_value());
}

void SharedFrameBufferTest::publish_rejectsWrongSizeAndConvertsFormat()
{
    const QString name = uniqueMappingName();
    QString error;
    std::optional<SharedFrameReader> reader =
        SharedFrameReader::create(name, kFrameSize, 1, &error);
    QVERIFY2(reader.has_value(), qPrintable(error));
    std::optional<SharedFrameWriter> writer = SharedFrameWriter::open(name, kFrameSize, 1, &error);
    QVERIFY2(writer.has_value(), qPrintable(error));

    QVERIFY(!writer->publish(uniformFrame(QSize(10, 10), 1)));
    QVERIFY(!reader->takeLatest().has_value());

    QImage rgb(kFrameSize, QImage::Format_RGB32);
    rgb.fill(QColor(10, 20, 30));
    QVERIFY(writer->publish(rgb));
    const std::optional<QImage> taken = reader->takeLatest();
    QVERIFY(taken.has_value());
    QCOMPARE(taken->pixel(5, 5), qRgb(10, 20, 30));
}

QTEST_GUILESS_MAIN(SharedFrameBufferTest)
#include "tst_sharedframebuffer.moc"
