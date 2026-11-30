/**
 * @file   tst_jsonfile.cpp
 * @brief  `core/JsonFile.hpp` 的读写用例。
 *
 * @details
 * 这层是所有配置 / 小部件数据的公共读写路径，边界比正常路径更重要：
 * - 文件不存在与「打不开」要能分开（前者按无配置启动，后者要提示用户）；
 * - 超过上限的文件不读进内存；
 * - 空对象必须写成 `{}`：`QJsonDocument(QJsonObject())` 是 null 文档，会写出 `null`，
 *   下次读回来就变成「根节点不是对象」，等于自己写坏自己的配置；
 * - 写入失败不留半截文件，读回内容与写入内容一致。
 */
#include <QJsonArray>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <QtTest/QtTest>

#include "core/JsonFile.hpp"

namespace
{
using my_dock::core::JsonFileStatus;
using my_dock::core::JsonWriteStatus;
using my_dock::core::readJsonObjectFile;
using my_dock::core::writeJsonObjectFile;

/// 读写用的上限：够大，只有专门的「超限」用例才压到更小。
constexpr qint64 kMaxBytes = 64 * 1024;
}  // namespace

/**
 * @brief JsonFile 用例。
 */
class JsonFileTest : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void missingFileIsReportedAsMissing();
    void tooLargeFileIsRejectedWithoutParsing();
    void roundTripKeepsContent();
    void emptyObjectIsWrittenAsJsonObject();
    void malformedJsonReportsParseFailed();

private:
    QTemporaryDir m_dir;  ///< 每个用例一个独立临时目录
};

void JsonFileTest::init()
{
    QVERIFY(m_dir.isValid());
}

void JsonFileTest::cleanup()
{
    // 每个用例用独立文件，留空即可：QTemporaryDir 析构时整体清理
}

void JsonFileTest::missingFileIsReportedAsMissing()
{
    const QString path = m_dir.filePath(QStringLiteral("absent.json"));
    const auto result = readJsonObjectFile(path, kMaxBytes);
    QCOMPARE(result.status, JsonFileStatus::Missing);
    QVERIFY(result.object.isEmpty());
}

void JsonFileTest::tooLargeFileIsRejectedWithoutParsing()
{
    const QString path = m_dir.filePath(QStringLiteral("big.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // 合法 JSON 但远超上限：必须按「太大」拒绝，而不是读进来解析
    file.write(QByteArray(kMaxBytes + 16, ' '));
    file.close();

    const auto result = readJsonObjectFile(path, kMaxBytes);
    QCOMPARE(result.status, JsonFileStatus::TooLarge);
    QVERIFY(result.size > kMaxBytes);
}

void JsonFileTest::roundTripKeepsContent()
{
    const QString path = m_dir.filePath(QStringLiteral("roundtrip.json"));
    QJsonObject source;
    source.insert(QStringLiteral("name"), QStringLiteral("dock"));
    source.insert(QStringLiteral("width"), 120);
    source.insert(QStringLiteral("list"), QJsonArray{1, 2, 3});

    const auto written = writeJsonObjectFile(path, source);
    QCOMPARE(written.status, JsonWriteStatus::Ok);

    const auto read = readJsonObjectFile(path, kMaxBytes);
    QCOMPARE(read.status, JsonFileStatus::Ok);
    QCOMPARE(read.object, source);
}

void JsonFileTest::emptyObjectIsWrittenAsJsonObject()
{
    const QString path = m_dir.filePath(QStringLiteral("empty.json"));
    const auto written = writeJsonObjectFile(path, QJsonObject());
    QCOMPARE(written.status, JsonWriteStatus::Ok);

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray payload = file.readAll();
    file.close();
    // 空对象要序列化成对象（缩进格式下是 "{\n}"），绝不能是 `null`——那会让下次读取落到 NotObject
    QVERIFY(!payload.contains("null"));
    QString compact = QString::fromUtf8(payload);
    compact.remove(QRegularExpression(QStringLiteral("\\s")));
    QCOMPARE(compact, QStringLiteral("{}"));

    const auto read = readJsonObjectFile(path, kMaxBytes);
    QCOMPARE(read.status, JsonFileStatus::Ok);
    QVERIFY(read.object.isEmpty());
}

void JsonFileTest::malformedJsonReportsParseFailed()
{
    const QString path = m_dir.filePath(QStringLiteral("broken.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("{\"name\": }");
    file.close();

    const auto result = readJsonObjectFile(path, kMaxBytes);
    QCOMPARE(result.status, JsonFileStatus::ParseFailed);
    QVERIFY(!result.detail.isEmpty());
}

QTEST_GUILESS_MAIN(JsonFileTest)
#include "tst_jsonfile.moc"
