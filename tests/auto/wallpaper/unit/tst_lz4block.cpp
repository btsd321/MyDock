/**
 * @file   tst_lz4block.cpp
 * @brief  decompressLz4Block 单测：正常解压、声明大小不符、越界声明、损坏数据与空块。
 */
#include <QByteArray>
#include <QString>
#include <QTest>

#include "FormatTestBytes.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/Lz4Block.hpp"

using my_dock::wallpaper::format::decompressLz4Block;
using my_dock::wallpaper::format::kMaxLz4BlockBytes;
using my_dock::wallpaper::format::testing::compressiblePayload;
using my_dock::wallpaper::format::testing::lz4Compress;

/**
 * @brief LZ4 块解压用例。
 */
class Lz4BlockTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 声明大小正确时解出原文。
    void decompress_exactSize_roundTrips();
    /// @brief 声明大小大于或小于实际解出长度都失败。
    void decompress_sizeMismatch_fails();
    /// @brief 负数与超过上限的声明大小在分配前拒绝。
    void decompress_invalidDeclaredSize_fails();
    /// @brief 损坏的压缩数据失败且不越界。
    void decompress_corruptData_fails();
    /// @brief 声明 0 字节时只接受空块。
    void decompress_zeroSize_acceptsOnlyEmptyBlock();
};

void Lz4BlockTest::decompress_exactSize_roundTrips()
{
    const QByteArray source = compressiblePayload(10000);
    const QByteArray block = lz4Compress(source);
    QVERIFY(block.size() < source.size());
    QString error;
    const auto result = decompressLz4Block(block, source.size(), &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QCOMPARE(*result, source);
}

void Lz4BlockTest::decompress_sizeMismatch_fails()
{
    const QByteArray source = compressiblePayload(4096);
    const QByteArray block = lz4Compress(source);
    QString error;
    QVERIFY(!decompressLz4Block(block, source.size() + 1, &error).has_value());
    QVERIFY(!error.isEmpty());
    error.clear();
    QVERIFY(!decompressLz4Block(block, source.size() - 1, &error).has_value());
    QVERIFY(!error.isEmpty());
    // error 可以为空指针
    QVERIFY(!decompressLz4Block(block, source.size() + 7, nullptr).has_value());
}

void Lz4BlockTest::decompress_invalidDeclaredSize_fails()
{
    const QByteArray block = lz4Compress(compressiblePayload(64));
    QString error;
    QVERIFY(!decompressLz4Block(block, -1, &error).has_value());
    QVERIFY(!error.isEmpty());
    QVERIFY(!decompressLz4Block(block, kMaxLz4BlockBytes + 1, &error).has_value());
}

void Lz4BlockTest::decompress_corruptData_fails()
{
    const QByteArray source = compressiblePayload(2048);
    QByteArray block = lz4Compress(source);
    // 截掉后半个块：safe 解压必须报错而不是读越界
    block.truncate(block.size() / 2);
    QVERIFY(!decompressLz4Block(block, source.size(), nullptr).has_value());

    const QByteArray garbage(64, static_cast<char>(0xFF));
    QVERIFY(!decompressLz4Block(garbage, 1024, nullptr).has_value());
    QVERIFY(!decompressLz4Block(QByteArray(), 16, nullptr).has_value());
}

void Lz4BlockTest::decompress_zeroSize_acceptsOnlyEmptyBlock()
{
    const auto empty = decompressLz4Block(QByteArray(1, '\0'), 0, nullptr);
    QVERIFY(empty.has_value());
    QVERIFY(empty->isEmpty());
    QVERIFY(decompressLz4Block(QByteArray(), 0, nullptr).has_value());
    QVERIFY(!decompressLz4Block(QByteArrayLiteral("\x10\x41"), 0, nullptr).has_value());
}

QTEST_GUILESS_MAIN(Lz4BlockTest)

#include "tst_lz4block.moc"
