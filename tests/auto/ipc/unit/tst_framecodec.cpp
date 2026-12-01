/**
 * @file   tst_framecodec.cpp
 * @brief  `ipc::FrameCodec` 由调用方提供参数时的行为：协议版本、负载上限与错误码表。
 *
 * @details
 * 帧格式的逐字节规则在小部件参数下由 `tests/auto/widgets/unit/tst_widgetcodec` 覆盖；
 * 这里只验证「参数化」本身：
 * - 帧头 `ver` 与信封 `v` 都取 `Options::protocolVersion`，两端版本不同即拒绝；
 * - 负载上限取 `Options::maxPayloadBytes`；
 * - 错误码表为空时原文照留，非空时表外的码按 `internal` 接受。
 */

#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

#include "ipc/FrameCodec.hpp"

using my_dock::ipc::FrameCodec;
using my_dock::ipc::Message;

namespace
{
/**
 * @brief 按给定版本构造编解码器。
 * @param version 协议版本。
 * @return 编解码器。
 */
FrameCodec codecWithVersion(qint32 version)
{
    FrameCodec::Options options;
    options.protocolVersion = version;
    return FrameCodec(options);
}
}  // namespace

/**
 * @brief 参数化编解码用例集。
 */
class FrameCodecTest final : public QObject
{
    Q_OBJECT

private slots:
    /// 帧头 ver 与信封 v 写入调用方提供的版本
    void versionWrittenToHeaderAndEnvelope();
    /// 两端版本不同按帧头错误拒绝
    void mismatchedVersionRejected();
    /// 负载上限取调用方参数
    void customPayloadLimit();
    /// 错误码表为空时原文照留
    void emptyErrorTableKeepsCode();
    /// 错误码表非空时表外的码按 internal 接受
    void unknownErrorCodeMappedToInternal();
};

void FrameCodecTest::versionWrittenToHeaderAndEnvelope()
{
    const FrameCodec codec = codecWithVersion(3);
    const QByteArray frame = codec.encode(FrameCodec::request(QStringLiteral("demo.ping"), 1));
    QCOMPARE(static_cast<quint8>(frame.at(0)), my_dock::ipc::kFrameMagicFirst);
    QCOMPARE(static_cast<quint8>(frame.at(1)), my_dock::ipc::kFrameMagicSecond);
    QCOMPARE(static_cast<quint8>(frame.at(2)), quint8{3});
    QCOMPARE(static_cast<quint8>(frame.at(3)), quint8{0});
    const QJsonObject envelope =
        QJsonDocument::fromJson(frame.mid(my_dock::ipc::kFrameHeaderBytes)).object();
    QCOMPARE(envelope.value(QStringLiteral("v")).toInt(), 3);

    QByteArray buffer = frame;
    Message decoded;
    QCOMPARE(codec.decode(buffer, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.method, QStringLiteral("demo.ping"));
    QVERIFY(buffer.isEmpty());
}

void FrameCodecTest::mismatchedVersionRejected()
{
    QByteArray buffer =
        codecWithVersion(2).encode(FrameCodec::event(QStringLiteral("demo.changed")));
    const QByteArray original = buffer;
    Message decoded;
    QCOMPARE(codecWithVersion(1).decode(buffer, &decoded), FrameCodec::Result::BadHeader);
    QCOMPARE(buffer, original);
}

void FrameCodecTest::customPayloadLimit()
{
    FrameCodec::Options options;
    options.maxPayloadBytes = 16;
    const FrameCodec small(options);
    QByteArray buffer = FrameCodec(FrameCodec::Options{})
                            .encode(FrameCodec::request(QStringLiteral("demo.long.method"), 1));
    QVERIFY(buffer.size() - my_dock::ipc::kFrameHeaderBytes > 16);
    Message decoded;
    QCOMPARE(small.decode(buffer, &decoded), FrameCodec::Result::FrameTooLarge);
}

void FrameCodecTest::emptyErrorTableKeepsCode()
{
    const FrameCodec codec(FrameCodec::Options{});
    QByteArray buffer =
        codec.encode(FrameCodec::errorResponse(4, QStringLiteral("quota_exceeded"), u"x"));
    Message decoded;
    QCOMPARE(codec.decode(buffer, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.errorCode, QStringLiteral("quota_exceeded"));
}

void FrameCodecTest::unknownErrorCodeMappedToInternal()
{
    FrameCodec::Options options;
    options.knownErrorCodes = {my_dock::ipc::errorUnknownMethod(), my_dock::ipc::errorInternal()};
    const FrameCodec codec(options);

    QByteArray known =
        codec.encode(FrameCodec::errorResponse(5, my_dock::ipc::errorUnknownMethod(), u"x"));
    Message decoded;
    QCOMPARE(codec.decode(known, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.errorCode, QStringLiteral("unknown_method"));

    QByteArray unknown =
        codec.encode(FrameCodec::errorResponse(6, QStringLiteral("quota_exceeded"), u"x"));
    QCOMPARE(codec.decode(unknown, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.errorCode, QStringLiteral("internal"));
}

QTEST_GUILESS_MAIN(FrameCodecTest)
#include "tst_framecodec.moc"
