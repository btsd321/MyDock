/**
 * @file   tst_pkgarchive.cpp
 * @brief  PkgArchive 单测：索引解析、查找、原样与 LZ4 链条目、截断、magic 错、越界与超限。
 *
 * @details 内存版（fromBytes）与文件版（open）共用同一组合成字节，两条路径的判定必须一致。
 */
#include <QByteArray>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <limits>

#include "FormatTestBytes.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/PkgArchive.hpp"

using my_dock::wallpaper::format::kMaxPkgEntries;
using my_dock::wallpaper::format::kMaxPkgPathBytes;
using my_dock::wallpaper::format::PkgArchive;
using my_dock::wallpaper::format::PkgEntry;
using my_dock::wallpaper::format::testing::ByteWriter;
using my_dock::wallpaper::format::testing::compressiblePayload;
using my_dock::wallpaper::format::testing::makeLz4Chain;
using my_dock::wallpaper::format::testing::makePkg;
using my_dock::wallpaper::format::testing::PkgFile;

namespace
{
/**
 * @brief 两个原样条目 + 一个 LZ4 链条目的样例包。
 * @return pkg 字节。
 */
QByteArray samplePkg()
{
    return makePkg({PkgFile("scene.json", "{\"objects\":[]}"),
                    PkgFile("materials/Foo.json", "{\"passes\":[]}"),
                    PkgFile("materials/big.bin", makeLz4Chain(compressiblePayload(20000), 8192))});
}
}  // namespace

/**
 * @brief PKG 容器用例。
 */
class PkgArchiveTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 正常包：版本、条目顺序、绝对偏移与原样读取。
    void fromBytes_validPackage_listsEntries();
    /// @brief 查找大小写不敏感，并容忍反斜杠与开头斜杠。
    void find_isCaseInsensitive();
    /// @brief LZ4 链条目自动解压成原文。
    void readEntry_lz4Chain_decompresses();
    /// @brief 文件版只按条目读取，结果与内存版一致。
    void open_file_matchesInMemory();
    /// @brief magic 不对、条目数非法、路径过长都失败。
    void fromBytes_badHeader_fails();
    /// @brief 在索引任意位置截断都失败。
    void fromBytes_truncatedIndex_fails();
    /// @brief 条目越过文件末尾时打开失败。
    void fromBytes_entryOutOfBounds_fails();
    /// @brief 调用方构造的越界条目在读取时被拒绝。
    void readEntry_forgedEntry_fails();
    /// @brief LZ4 链块损坏时读取失败。
    void readEntry_corruptChain_fails();
    /// @brief 形似链头但不恰好占满条目的数据按原样返回。
    void readEntry_chainLookalike_returnedRaw();
    /// @brief 不存在的路径与不存在的文件。
    void read_missing_fails();
};

void PkgArchiveTest::fromBytes_validPackage_listsEntries()
{
    const QByteArray bytes = samplePkg();
    QString error;
    const auto archive = PkgArchive::fromBytes(bytes, &error);
    QVERIFY2(archive, qPrintable(error));
    QCOMPARE(archive->version(), QStringLiteral("PKGV0022"));
    const QList<PkgEntry>& entries = archive->entries();
    QCOMPARE(entries.size(), 3);
    QCOMPARE(entries.at(0).path, QStringLiteral("scene.json"));
    QCOMPARE(entries.at(1).path, QStringLiteral("materials/Foo.json"));
    // 偏移已换成绝对偏移：第一个条目紧跟索引
    const QByteArray first = bytes.mid(entries.at(0).offset, entries.at(0).length);
    QCOMPARE(first, QByteArrayLiteral("{\"objects\":[]}"));
    const auto data = archive->read(QStringLiteral("scene.json"), &error);
    QVERIFY2(data.has_value(), qPrintable(error));
    QCOMPARE(*data, QByteArrayLiteral("{\"objects\":[]}"));
}

void PkgArchiveTest::find_isCaseInsensitive()
{
    const auto archive = PkgArchive::fromBytes(samplePkg(), nullptr);
    QVERIFY(archive);
    QVERIFY(archive->find(QStringLiteral("MATERIALS/foo.JSON")).has_value());
    QVERIFY(archive->find(QStringLiteral("materials\\foo.json")).has_value());
    QVERIFY(archive->find(QStringLiteral("/Scene.json")).has_value());
    QCOMPARE(archive->find(QStringLiteral("materials/foo.json"))->path,
             QStringLiteral("materials/Foo.json"));
    QVERIFY(!archive->find(QStringLiteral("materials/foo")).has_value());
}

void PkgArchiveTest::readEntry_lz4Chain_decompresses()
{
    const auto archive = PkgArchive::fromBytes(samplePkg(), nullptr);
    QVERIFY(archive);
    const auto entry = archive->find(QStringLiteral("materials/big.bin"));
    QVERIFY(entry.has_value());
    QVERIFY(entry->length < 20000);
    QString error;
    const auto data = archive->readEntry(*entry, &error);
    QVERIFY2(data.has_value(), qPrintable(error));
    QCOMPARE(*data, compressiblePayload(20000));
}

void PkgArchiveTest::open_file_matchesInMemory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("scene.pkg"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(samplePkg()), static_cast<qint64>(samplePkg().size()));
    }
    QString error;
    const auto archive = PkgArchive::open(path, &error);
    QVERIFY2(archive, qPrintable(error));
    QCOMPARE(archive->entries().size(), 3);
    const auto json = archive->read(QStringLiteral("scene.json"), &error);
    QVERIFY2(json.has_value(), qPrintable(error));
    QCOMPARE(*json, QByteArrayLiteral("{\"objects\":[]}"));
    const auto big = archive->read(QStringLiteral("materials/big.bin"), &error);
    QVERIFY2(big.has_value(), qPrintable(error));
    QCOMPARE(*big, compressiblePayload(20000));

    // 文件版同样拒绝截断的包
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(samplePkg().left(20));
    }
    QVERIFY(!PkgArchive::open(path, &error));
    QVERIFY(!error.isEmpty());
}

void PkgArchiveTest::fromBytes_badHeader_fails()
{
    QString error;
    QVERIFY(!PkgArchive::fromBytes(makePkg({}, "PKGX0022"), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!PkgArchive::fromBytes(makePkg({}, "PKGV00"), nullptr));
    QVERIFY(!PkgArchive::fromBytes(makePkg({}, "PKGV00ab"), nullptr));

    ByteWriter negativeCount;
    negativeCount.sized("PKGV0022").i32(-1);
    QVERIFY(!PkgArchive::fromBytes(negativeCount.bytes(), nullptr));

    ByteWriter tooMany;
    tooMany.sized("PKGV0022").i32(kMaxPkgEntries + 1);
    QVERIFY(!PkgArchive::fromBytes(tooMany.bytes(), nullptr));

    ByteWriter longPath;
    longPath.sized("PKGV0022").i32(1).i32(kMaxPkgPathBytes + 1);
    QVERIFY(!PkgArchive::fromBytes(longPath.bytes(), nullptr));

    // 合法的空包
    const auto empty = PkgArchive::fromBytes(makePkg({}), &error);
    QVERIFY(empty);
    QVERIFY(empty->entries().isEmpty());
}

void PkgArchiveTest::fromBytes_truncatedIndex_fails()
{
    const QByteArray bytes = makePkg({PkgFile("a.json", "{}"), PkgFile("b.json", "[]")});
    // 索引长度：magic(4+8) + count(4) + 2 × (4 + 6 + 4 + 4)
    const qsizetype indexBytes = 12 + 4 + 2 * 18;
    for (qsizetype cut = 0; cut < indexBytes; ++cut)
    {
        QVERIFY2(!PkgArchive::fromBytes(bytes.left(cut), nullptr),
                 qPrintable(QString::number(cut)));
    }
}

void PkgArchiveTest::fromBytes_entryOutOfBounds_fails()
{
    QByteArray bytes = makePkg({PkgFile("a.bin", QByteArray(16, 'x'))});
    // 去掉最后一个数据字节：条目越过文件末尾
    bytes.chop(1);
    QString error;
    QVERIFY(!PkgArchive::fromBytes(bytes, &error));
    QVERIFY(!error.isEmpty());

    // 偏移字段写成 0xFFFFFFFF：uint32 相加不能溢出成合法值
    ByteWriter forged;
    forged.sized("PKGV0022").i32(1).sized("a.bin").u32(0xFFFFFFFFU).u32(0xFFFFFFFFU);
    QVERIFY(!PkgArchive::fromBytes(forged.bytes(), nullptr));
}

void PkgArchiveTest::readEntry_forgedEntry_fails()
{
    const auto archive = PkgArchive::fromBytes(samplePkg(), nullptr);
    QVERIFY(archive);
    PkgEntry forged;
    forged.path = QStringLiteral("forged");
    forged.offset = 0;
    forged.length = samplePkg().size() + 1;
    QVERIFY(!archive->readEntry(forged, nullptr).has_value());
    forged.offset = -4;
    forged.length = 4;
    QVERIFY(!archive->readEntry(forged, nullptr).has_value());
    forged.offset = std::numeric_limits<qint64>::max();
    forged.length = 1;
    QVERIFY(!archive->readEntry(forged, nullptr).has_value());
}

void PkgArchiveTest::readEntry_corruptChain_fails()
{
    QByteArray chain = makeLz4Chain(compressiblePayload(20000), 8192);
    // 第一块数据整段填成 0xFF：结构仍恰好占满条目（会被识别为链），但块本身损坏。
    // 只改块内字节，块长取自块头，避免改坏后面的块头让探测退回「原样存储」
    const qsizetype firstBlockStart = 8 + 8;
    const qsizetype firstBlockBytes =
        static_cast<quint8>(chain.at(12)) |
        (static_cast<qsizetype>(static_cast<quint8>(chain.at(13))) << 8);
    QVERIFY(firstBlockBytes > 0);
    for (qsizetype index = firstBlockStart; index < firstBlockStart + firstBlockBytes; ++index)
    {
        chain[index] = static_cast<char>(0xFF);
    }
    const auto archive = PkgArchive::fromBytes(makePkg({PkgFile("big.bin", chain)}), nullptr);
    QVERIFY(archive);
    QString error;
    QVERIFY(!archive->read(QStringLiteral("big.bin"), &error).has_value());
    QVERIFY(!error.isEmpty());
}

void PkgArchiveTest::readEntry_chainLookalike_returnedRaw()
{
    // 链头声明的原始大小不大于存储长度：不可能是压缩链，按原样返回
    ByteWriter small;
    small.u64(4).raw("abcdefgh");
    // 声明了链，但块序列比条目短一截（剩余字节）：同样按原样返回
    QByteArray trailing = makeLz4Chain(compressiblePayload(20000), 8192);
    trailing.append('!');
    const auto archive = PkgArchive::fromBytes(
        makePkg({PkgFile("small.bin", small.bytes()), PkgFile("trailing.bin", trailing)}), nullptr);
    QVERIFY(archive);
    QCOMPARE(*archive->read(QStringLiteral("small.bin"), nullptr), small.bytes());
    QCOMPARE(*archive->read(QStringLiteral("trailing.bin"), nullptr), trailing);
}

void PkgArchiveTest::read_missing_fails()
{
    const auto archive = PkgArchive::fromBytes(samplePkg(), nullptr);
    QVERIFY(archive);
    QString error;
    QVERIFY(!archive->read(QStringLiteral("nope.json"), &error).has_value());
    QVERIFY(!error.isEmpty());

    QTemporaryDir dir;
    error.clear();
    QVERIFY(!PkgArchive::open(dir.filePath(QStringLiteral("missing.pkg")), &error));
    QVERIFY(!error.isEmpty());
}

QTEST_GUILESS_MAIN(PkgArchiveTest)

#include "tst_pkgarchive.moc"
