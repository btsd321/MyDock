/**
 * @file   tst_widgetcodec.cpp
 * @brief  小部件 IPC 编解码器的单元测试：8 字节帧头、分帧、半包 / 粘包、信封校验与边界。
 *
 * @details
 * 用例覆盖契约 [docs/widget-host.md](../../../../docs/widget-host.md) §3 与
 * `src/ipc/FrameCodec.hpp` 在小部件协议参数（`widgetCodecOptions()`）下的全部行为：
 * - 帧布局（magic `MD` + 版本 + flags + 负载长度小端，长度只计负载）与逐字节喂入、
 *   两帧粘连、帧头 / 负载不完整；
 * - 数据不足时不消费缓冲区、不修改输出消息；
 * - 帧头三类错误（magic / 版本 / flags）返回 `BadHeader`，超限长度、长度 0、坏 JSON、
 *   坏信封返回各自的 `Result`；
 * - `v` / `type` / `id` / `ok` / `error.code` / `params` 各条信封规则；
 * - 未知 method 保留原文、未知错误码按 internal 接受、事件不得带 id；
 * - 中文与 emoji 原样往返、1 MiB 负载边界的往返。
 *
 * @note `1 MiB` 用例只做一次序列化 + 一次解析，耗时在几十毫秒量级；断言刻意避免
 *       `QCOMPARE` 大字符串，失败时不会把 1 MiB 内容打印到 ctest 日志里。
 */

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QtTest>
#include <limits>

#include "ipc/FrameCodec.hpp"
#include "widgets/host/WidgetProtocol.hpp"

using my_dock::ipc::FrameCodec;
using my_dock::ipc::kFrameFlagCompressed;
using my_dock::ipc::kFrameFlagKnownMask;
using my_dock::ipc::kFrameHeaderBytes;
using my_dock::ipc::kFrameMagicFirst;
using my_dock::ipc::kFrameMagicSecond;
using my_dock::ipc::Message;
using my_dock::ipc::MessageType;
using my_dock::widgets::ErrorCode;
using my_dock::widgets::errorCodeName;
using my_dock::widgets::kMaxFrameBytes;
using my_dock::widgets::kProtocolVersion;
using my_dock::widgets::methodName;
using my_dock::widgets::WidgetMethod;

namespace
{
/**
 * @brief 小部件协议参数下的编解码器。
 * @return
 * 进程内唯一实例（无状态，可共享）。

 */
const FrameCodec& codec()
{
    static const FrameCodec instance(my_dock::widgets::widgetCodecOptions());
    return instance;
}

/**
 * @brief 8 字节帧头的各字段，便于用例独立拼出各种非法帧头。
 */
struct RawHeader
{
    quint8 magicFirst{kFrameMagicFirst};                    ///< 首字节
    quint8 magicSecond{kFrameMagicSecond};                  ///< 次字节
    quint8 version{static_cast<quint8>(kProtocolVersion)};  ///< ver
    quint8 flags{0};                                        ///< flags
    quint32 payloadLength{0};                               ///< 负载长度（小端写入）
};

/**
 * @brief 按给定帧头拼一帧。
 * @param header 帧头字段。
 * @param payload UTF-8 紧凑 JSON 负载。
 * @return 完整帧字节：8 字节帧头 + 负载。
 * @note 测试侧独立实现，不复用被测代码，才能验证帧头各字段的位置与字节序。
 */
QByteArray makeFrame(const RawHeader& header, const QByteArray& payload)
{
    QByteArray frame;
    frame.append(static_cast<char>(header.magicFirst));
    frame.append(static_cast<char>(header.magicSecond));
    frame.append(static_cast<char>(header.version));
    frame.append(static_cast<char>(header.flags));
    frame.append(static_cast<char>(header.payloadLength & 0xFFU));
    frame.append(static_cast<char>((header.payloadLength >> 8) & 0xFFU));
    frame.append(static_cast<char>((header.payloadLength >> 16) & 0xFFU));
    frame.append(static_cast<char>((header.payloadLength >> 24) & 0xFFU));
    frame.append(payload);
    return frame;
}

/**
 * @brief 用合法帧头拼一帧。
 * @param payload UTF-8 紧凑 JSON 负载。
 * @return 完整帧字节，负载长度写进帧头。
 */
QByteArray makeFrame(const QByteArray& payload)
{
    RawHeader header;
    header.payloadLength = static_cast<quint32>(payload.size());
    return makeFrame(header, payload);
}

/**
 * @brief 只拼一个合法帧头，用来构造「超限」「帧头不完整」「长度 0」用例。
 * @param length 帧头声明的负载字节数。
 * @return 8 字节缓冲区。
 */
QByteArray makeHeader(quint32 length)
{
    RawHeader header;
    header.payloadLength = length;
    return makeFrame(header, {});
}

/**
 * @brief 读帧头里的负载长度（测试侧独立实现）。
 * @param buffer 至少 8 字节的缓冲区。
 * @return 帧头声明的负载字节数。
 */
quint32 headerPayloadLength(const QByteArray& buffer)
{
    const auto byteAt = [&buffer](qsizetype index)
    {
        return static_cast<quint32>(static_cast<uchar>(buffer.at(index)));
    };
    return byteAt(4) | (byteAt(5) << 8) | (byteAt(6) << 16) | (byteAt(7) << 24);
}

/**
 * @brief 把信封对象序列化成紧凑 JSON 负载。
 * @param envelope 信封对象。
 * @return UTF-8 紧凑 JSON。
 */
QByteArray jsonPayload(const QJsonObject& envelope)
{
    return QJsonDocument(envelope).toJson(QJsonDocument::Compact);
}

/**
 * @brief 一个字段齐全的合法请求信封。
 * @return `{"v":1,"type":"request","id":1,"method":"widget.list"}`。
 */
QJsonObject validRequestEnvelope()
{
    return {{QStringLiteral("v"), kProtocolVersion},
            {QStringLiteral("type"), QStringLiteral("request")},
            {QStringLiteral("id"), 1},
            {QStringLiteral("method"), QStringLiteral("widget.list")}};
}

/**
 * @brief 一个字段齐全的合法事件信封。
 * @return `{"v":1,"type":"event","method":"host.error","params":{}}`。
 */
QJsonObject validEventEnvelope()
{
    return {{QStringLiteral("v"), kProtocolVersion},
            {QStringLiteral("type"), QStringLiteral("event")},
            {QStringLiteral("method"), QStringLiteral("host.error")},
            {QStringLiteral("params"), QJsonObject{}}};
}

/**
 * @brief 构造一个「有辨识度」的消息，用来证明解码失败时输出参数没被改写。
 * @return 各字段都非默认值的消息。
 */
Message sentinelMessage()
{
    Message message;
    message.type = MessageType::Event;
    message.id = 42;
    message.method = QStringLiteral("sentinel.method");
    message.params = {{QStringLiteral("key"), QStringLiteral("value")}};
    message.ok = true;
    message.result = QJsonValue(123);
    message.errorCode = errorCodeName(ErrorCode::InvalidParams);
    message.errorMessage = QStringLiteral("哨兵消息");
    return message;
}

/**
 * @brief 比较两条消息的全部字段。
 * @param left 左值。
 * @param right 右值。
 * @return 完全一致返回 true。
 * @note `Message` 没有 `operator==`（它属于契约头文件，不能加），因此在这里逐字段比较。
 */
bool sameMessage(const Message& left, const Message& right)
{
    return left.type == right.type && left.id == right.id && left.method == right.method &&
           left.params == right.params && left.ok == right.ok && left.result == right.result &&
           left.errorCode == right.errorCode && left.errorMessage == right.errorMessage;
}
}  // namespace

/**
 * @brief 编解码器用例集。
 *
 * @note Qt Test 的 `Totals` 把 `initTestCase` / `cleanupTestCase` 各算一个用例，
 *       因此日志里的 `passed` 数 = 下面的槽函数数 + 2；增删用例时两边一起核对。
 */
class WidgetCodecTest : public QObject
{
    Q_OBJECT

private slots:
    /// 编码结果的帧头布局：magic / 版本 / flags，负载长度只计负载
    void frameHeaderLayout();
    /// 四个工厂函数的字段与默认值
    void factoryShapes();
    /// 逐字节喂入：只有最后一个字节才解出
    void decodeByteByByte();
    /// 两帧粘连一次喂入：一次只解一帧，剩余字节保留
    void decodeTwoFramesInOneBuffer();
    /// 成功时恰好消费 8 + payloadLen 字节
    void decodeConsumesExactlyFrameBytes();
    /// 帧头不完整（0…7 字节）：一直 NeedMoreData，且缓冲区不被修改
    void incompleteHeaderNeedsMoreData();
    /// 帧头 magic 首字节 / 次字节错返回 BadHeader
    void badMagicRejected();
    /// 帧头版本不符返回 BadHeader
    void badHeaderVersionRejected();
    /// 帧头 flags 非零（压缩位 / 未定义位）返回 BadHeader
    void badFlagsRejected();
    /// 负载不完整后补齐：先 NeedMoreData，补齐后解出
    void incompletePayloadNeedsMoreData();
    /// NeedMoreData 不修改缓冲区与输出消息
    void needMoreDataKeepsState();
    /// 长度字段超限（含极大值）返回 FrameTooLarge
    void overlongLengthRejected();
    /// 长度字段为 0 返回 BadEnvelope
    void zeroLengthRejected();
    /// 负载不是合法 JSON 返回 BadJson
    void badJsonRejected();
    /// 协议版本缺失或不匹配返回 BadEnvelope
    void badVersionRejected();
    /// type 非法返回 BadEnvelope
    void badTypeRejected();
    /// 请求 id 为 0 / 负数 / 非整数 / 超 qint32 范围 / 缺失返回 BadEnvelope
    void requestIdRejected();
    /// 响应的 id 由调用方比对，编解码器只保证往返
    void responseIdNotCorrelated();
    /// ok:false 时 error.code 缺失或非字符串返回 BadEnvelope
    void responseErrorCodeRequired();
    /// 未知错误码按 internal 接受，不返回 BadEnvelope
    void unknownErrorCodeAccepted();
    /// 事件带 id 返回 BadEnvelope
    void eventWithIdRejected();
    /// 未知 method 保留原文，供调用方回 unknown_method
    void unknownMethodKept();
    /// params 缺省视为 {}，存在但不是对象则返回 BadEnvelope
    void paramsMustBeObject();
    /// 中文与 emoji 原样往返
    void utf8RoundTrip();
    /// 载荷恰好 1 MiB 可往返；1 MiB + 1 为 FrameTooLarge
    void maxPayloadRoundTrip();
};

void WidgetCodecTest::frameHeaderLayout()
{
    const QJsonObject params{{QStringLiteral("type"), QStringLiteral("clock")}};
    const Message message = FrameCodec::request(methodName(WidgetMethod::WidgetAdd), 7, params);
    const QByteArray frame = codec().encode(message);

    // 8 字节固定头 + 紧凑 JSON；帧头固定 magic 'M' 'D'、ver = kProtocolVersion、flags = 0
    QVERIFY(frame.size() > kFrameHeaderBytes);
    QCOMPARE(kFrameHeaderBytes, static_cast<qsizetype>(8));
    QByteArray expectedPrefix;
    expectedPrefix.append(static_cast<char>(kFrameMagicFirst));
    expectedPrefix.append(static_cast<char>(kFrameMagicSecond));
    expectedPrefix.append(static_cast<char>(static_cast<quint8>(kProtocolVersion)));
    expectedPrefix.append('\0');  // flags
    QCOMPARE(frame.left(expectedPrefix.size()), expectedPrefix);

    // 负载长度只计 JSON 负载，不含 8 字节帧头
    const qsizetype payloadSize = frame.size() - kFrameHeaderBytes;
    QCOMPARE(headerPayloadLength(frame), static_cast<quint32>(payloadSize));

    // 负载必须是紧凑 JSON（不含换行与空格缩进），且能解析回同一个信封
    const QByteArray payload = frame.mid(kFrameHeaderBytes);
    QVERIFY(!payload.contains('\n'));
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    QVERIFY(document.isObject());

    const QJsonObject envelope = document.object();
    QCOMPARE(envelope.value(QStringLiteral("v")).toInt(), kProtocolVersion);
    QCOMPARE(envelope.value(QStringLiteral("type")).toString(), QStringLiteral("request"));
    QCOMPARE(envelope.value(QStringLiteral("id")).toInt(), 7);
    QCOMPARE(envelope.value(QStringLiteral("method")).toString(), QStringLiteral("widget.add"));
    QCOMPARE(envelope.value(QStringLiteral("params")).toObject(), params);
}

void WidgetCodecTest::factoryShapes()
{
    const QJsonObject params{{QStringLiteral("type"), QStringLiteral("clock")}};

    const Message request = FrameCodec::request(methodName(WidgetMethod::WidgetAdd), 7, params);
    QCOMPARE(request.type, MessageType::Request);
    QCOMPARE(request.id, 7);
    QCOMPARE(request.method, QStringLiteral("widget.add"));
    QCOMPARE(request.params, params);

    const Message ok = FrameCodec::response(
        7, QJsonObject{{QStringLiteral("instanceId"), QStringLiteral("w-3f2a")}});
    QCOMPARE(ok.type, MessageType::Response);
    QCOMPARE(ok.id, 7);
    QVERIFY(ok.ok);
    QCOMPARE(ok.result.toObject().value(QStringLiteral("instanceId")).toString(),
             QStringLiteral("w-3f2a"));

    const Message failed = FrameCodec::errorResponse(8, errorCodeName(ErrorCode::UnknownType),
                                                     QStringLiteral("没有这种小部件"));
    QCOMPARE(failed.type, MessageType::Response);
    QCOMPARE(failed.id, 8);
    QVERIFY(!failed.ok);
    QCOMPARE(failed.errorCode, errorCodeName(ErrorCode::UnknownType));
    QCOMPARE(failed.errorMessage, QStringLiteral("没有这种小部件"));

    const Message event = FrameCodec::event(methodName(WidgetMethod::WidgetChanged), params);
    QCOMPARE(event.type, MessageType::Event);
    QCOMPARE(event.id, 0);
    QCOMPARE(event.method, QStringLiteral("widget.changed"));
    QCOMPARE(event.params, params);

    // 默认参数：params 缺省为空对象，result 缺省为 null，错误说明缺省为空
    QVERIFY(FrameCodec::request(methodName(WidgetMethod::WidgetList), 1).params.isEmpty());
    QCOMPARE(FrameCodec::response(1).result, QJsonValue());
    QVERIFY(FrameCodec::errorResponse(1, errorCodeName(ErrorCode::Internal), {})
                .errorMessage.isEmpty());

    // 四种形状都编码再解回来：字段完全一致（编码器不校验、只保证往返）
    for (const Message& original : {request, ok, failed, event})
    {
        QByteArray buffer = codec().encode(original);
        Message decoded;
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
        QVERIFY(sameMessage(original, decoded));
        QVERIFY(buffer.isEmpty());
    }
}

void WidgetCodecTest::decodeByteByByte()
{
    const Message original =
        FrameCodec::request(methodName(WidgetMethod::WidgetConfigure), 3,
                            QJsonObject{{QStringLiteral("instanceId"), QStringLiteral("w-3f2a")}});
    const QByteArray frame = codec().encode(original);
    QVERIFY(frame.size() > kFrameHeaderBytes);

    QByteArray buffer;
    Message decoded;
    for (qsizetype index = 0; index < frame.size(); ++index)
    {
        buffer.append(frame.at(index));
        const FrameCodec::Result result = codec().decode(buffer, &decoded);
        if (index + 1 < frame.size())
        {
            // 少任何一个字节都不够，必须等下一次 readyRead
            QCOMPARE(result, FrameCodec::Result::NeedMoreData);
            QCOMPARE(buffer.size(), index + 1);
        }
        else
        {
            QCOMPARE(result, FrameCodec::Result::Ok);
        }
    }
    QVERIFY(sameMessage(original, decoded));
    QVERIFY(buffer.isEmpty());
}

void WidgetCodecTest::decodeTwoFramesInOneBuffer()
{
    const Message first = FrameCodec::request(methodName(WidgetMethod::HostPing), 1);
    const Message second =
        FrameCodec::event(methodName(WidgetMethod::WidgetQuarantined),
                          QJsonObject{{QStringLiteral("instanceId"), QStringLiteral("w-0001")},
                                      {QStringLiteral("reason"), QStringLiteral("load_crash")}});

    const QByteArray firstFrame = codec().encode(first);
    const QByteArray secondFrame = codec().encode(second);
    QByteArray buffer = firstFrame + secondFrame;
    const qsizetype totalBytes = buffer.size();

    Message decoded;
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QVERIFY(sameMessage(first, decoded));
    QCOMPARE(buffer.size(), totalBytes - firstFrame.size());
    QVERIFY(buffer.startsWith(secondFrame));

    Message secondDecoded;
    QCOMPARE(codec().decode(buffer, &secondDecoded), FrameCodec::Result::Ok);
    QVERIFY(sameMessage(second, secondDecoded));
    QVERIFY(buffer.isEmpty());

    // 缓冲区空了就是 NeedMoreData，而不是继续报告 Ok
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::NeedMoreData);
}

void WidgetCodecTest::decodeConsumesExactlyFrameBytes()
{
    const Message first = FrameCodec::request(methodName(WidgetMethod::WidgetList), 1);
    const Message second =
        FrameCodec::event(methodName(WidgetMethod::HostError),
                          QJsonObject{{QStringLiteral("message"), QStringLiteral("x")}});
    const QByteArray firstFrame = codec().encode(first);
    const QByteArray secondFrame = codec().encode(second);

    // 单独一帧时必须自洽：帧长 = 8 + 帧头声明的负载长度
    const quint32 declared = headerPayloadLength(firstFrame);
    QCOMPARE(kFrameHeaderBytes + static_cast<qsizetype>(declared), firstFrame.size());

    // 粘包时消费量必须恰好是这一帧的字节数，不能多吃也不能少吃
    QByteArray buffer = firstFrame + secondFrame;
    Message decoded;
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(buffer.size(), secondFrame.size());
    QVERIFY(buffer == secondFrame);
}

void WidgetCodecTest::incompleteHeaderNeedsMoreData()
{
    const QByteArray frame =
        codec().encode(FrameCodec::request(methodName(WidgetMethod::HostPing), 1));

    QByteArray buffer;
    Message decoded = sentinelMessage();
    // 0 字节与 1…7 字节都属于「帧头不完整」
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::NeedMoreData);
    for (qsizetype index = 0; index < kFrameHeaderBytes - 1; ++index)
    {
        buffer.append(frame.at(index));
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::NeedMoreData);
        QCOMPARE(buffer.size(), index + 1);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 补上第 8 个字节后帧头完整，但负载还没来：仍然 NeedMoreData
    buffer.append(frame.at(kFrameHeaderBytes - 1));
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::NeedMoreData);
    QCOMPARE(buffer.size(), kFrameHeaderBytes);
}

void WidgetCodecTest::badMagicRejected()
{
    // 首字节错：小写 'm'、0x00、'N'
    for (const quint8 bad : {quint8{0x00}, quint8{0x6D}, quint8{0x4E}})
    {
        RawHeader header;
        header.magicFirst = bad;
        QByteArray buffer = makeFrame(header, jsonPayload(validRequestEnvelope()));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadHeader);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 次字节错：0x00、'E'
    for (const quint8 bad : {quint8{0x00}, quint8{0x45}})
    {
        RawHeader header;
        header.magicSecond = bad;
        QByteArray buffer = makeFrame(header, jsonPayload(validRequestEnvelope()));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadHeader);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 帧头先判、负载上限后判：magic 错 + 极大 payloadLen 仍是 BadHeader
    RawHeader badAndHuge;
    badAndHuge.magicFirst = 0x00;
    badAndHuge.payloadLength = 0xFFFFFFFFU;
    QByteArray badHugeBuffer = makeFrame(badAndHuge, {});
    Message badHugeDecoded = sentinelMessage();
    QCOMPARE(codec().decode(badHugeBuffer, &badHugeDecoded), FrameCodec::Result::BadHeader);
    QVERIFY(sameMessage(sentinelMessage(), badHugeDecoded));
}

void WidgetCodecTest::badHeaderVersionRejected()
{
    // ver 为 0（旧版本）与 2（未来版本）都不兼容：不降级、不猜测
    for (const quint8 version : {quint8{0}, quint8{2}, quint8{0xFF}})
    {
        RawHeader header;
        header.version = version;
        QByteArray buffer = makeFrame(header, jsonPayload(validRequestEnvelope()));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadHeader);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 帧头 ver 正确但信封 v 不一致：两处各自校验，这里落到 BadEnvelope
    QJsonObject envelope = validRequestEnvelope();
    envelope.insert(QStringLiteral("v"), kProtocolVersion + 1);
    QByteArray buffer = makeFrame(jsonPayload(envelope));
    Message decoded = sentinelMessage();
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
    QVERIFY(sameMessage(sentinelMessage(), decoded));
}

void WidgetCodecTest::badFlagsRejected()
{
    // 已知位掩码自洽：bit0 压缩是已知位，0x80 是未定义位
    QVERIFY((kFrameFlagCompressed & kFrameFlagKnownMask) == kFrameFlagCompressed);
    QVERIFY((static_cast<quint8>(0x80) & kFrameFlagKnownMask) == 0);

    // 契约要求 flags == 0：压缩位、未定义位、以及两者混合都返回 BadHeader
    for (const quint8 flags :
         {kFrameFlagCompressed, quint8{0x02}, quint8{0x80}, quint8{0x03}, quint8{0xFF}})
    {
        RawHeader header;
        header.flags = flags;
        QByteArray buffer = makeFrame(header, jsonPayload(validRequestEnvelope()));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadHeader);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }
}

void WidgetCodecTest::incompletePayloadNeedsMoreData()
{
    const Message original =
        FrameCodec::request(methodName(WidgetMethod::WidgetSetVisible), 5,
                            QJsonObject{{QStringLiteral("instanceId"), QStringLiteral("*")},
                                        {QStringLiteral("visible"), true}});
    const QByteArray frame = codec().encode(original);

    // 只喂到「头部 + 一半负载」：头部声明了完整长度，因此必须继续等
    const qsizetype partialBytes = kFrameHeaderBytes + (frame.size() - kFrameHeaderBytes) / 2;
    QByteArray buffer = frame.left(partialBytes);
    Message decoded = sentinelMessage();
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::NeedMoreData);
    QCOMPARE(buffer.size(), partialBytes);
    QVERIFY(sameMessage(sentinelMessage(), decoded));

    // 补齐剩余字节后一次解出
    buffer.append(frame.mid(partialBytes));
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QVERIFY(sameMessage(original, decoded));
    QVERIFY(buffer.isEmpty());
}

void WidgetCodecTest::needMoreDataKeepsState()
{
    const QByteArray frame =
        codec().encode(FrameCodec::event(methodName(WidgetMethod::WidgetChanged),
                                         QJsonObject{{QStringLiteral("instances"), QJsonArray{}}}));
    QByteArray buffer = frame.left(frame.size() - 1);
    const QByteArray before = buffer;

    Message decoded = sentinelMessage();
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::NeedMoreData);
    // 缓冲区必须一个字节都不动，否则调用方下一次会拼错帧
    QCOMPARE(buffer, before);
    QVERIFY(sameMessage(sentinelMessage(), decoded));
}

void WidgetCodecTest::overlongLengthRejected()
{
    // 恰好 1 MiB + 1：超限。只造长度字段，不必真的分配 1 MiB 负载
    QByteArray tooLarge = makeHeader(static_cast<quint32>(kMaxFrameBytes) + 1U);
    Message decoded = sentinelMessage();
    QCOMPARE(codec().decode(tooLarge, &decoded), FrameCodec::Result::FrameTooLarge);
    QVERIFY(sameMessage(sentinelMessage(), decoded));

    // 故意极大的长度字段：先判超限，不去等那 4 GiB 数据
    QByteArray absurd = makeHeader(0xFFFFFFFFU);
    QCOMPARE(codec().decode(absurd, &decoded), FrameCodec::Result::FrameTooLarge);
    QVERIFY(sameMessage(sentinelMessage(), decoded));
}

void WidgetCodecTest::zeroLengthRejected()
{
    QByteArray buffer = makeHeader(0U);
    Message decoded = sentinelMessage();
    // 0 长度不可能装下信封：契约要求返回 BadEnvelope 而不是 Ok
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
    QVERIFY(sameMessage(sentinelMessage(), decoded));
}

void WidgetCodecTest::badJsonRejected()
{
    for (const QByteArray& payload : {QByteArray("{not json"), QByteArray("}"),
                                      QByteArray("{\"v\":1,\"type\":}"), QByteArray("[1,2,]")})
    {
        QByteArray buffer = makeFrame(payload);
        Message decoded = sentinelMessage();
        const FrameCodec::Result result = codec().decode(buffer, &decoded);
        QCOMPARE(result, FrameCodec::Result::BadJson);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 合法 JSON 但顶层不是对象：属于信封不合法，不是解析失败
    QByteArray arrayBuffer = makeFrame(QByteArray("[1,2]"));
    Message decoded;
    QCOMPARE(codec().decode(arrayBuffer, &decoded), FrameCodec::Result::BadEnvelope);
}

void WidgetCodecTest::badVersionRejected()
{
    // v 缺失
    QJsonObject missingVersion = validRequestEnvelope();
    missingVersion.remove(QStringLiteral("v"));
    // v 不匹配
    QJsonObject wrongVersion = validRequestEnvelope();
    wrongVersion.insert(QStringLiteral("v"), kProtocolVersion + 1);
    // v 是字符串：类型不对
    QJsonObject stringVersion = validRequestEnvelope();
    stringVersion.insert(QStringLiteral("v"), QString::number(kProtocolVersion));

    for (const QJsonObject& envelope : {missingVersion, wrongVersion, stringVersion})
    {
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }
}

void WidgetCodecTest::badTypeRejected()
{
    QJsonObject unknownType = validRequestEnvelope();
    unknownType.insert(QStringLiteral("type"), QStringLiteral("notify"));
    QJsonObject numericType = validRequestEnvelope();
    numericType.insert(QStringLiteral("type"), 1);
    QJsonObject missingType = validRequestEnvelope();
    missingType.remove(QStringLiteral("type"));

    for (const QJsonObject& envelope : {unknownType, numericType, missingType})
    {
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }
}

void WidgetCodecTest::requestIdRejected()
{
    // 0、负数、非整数、字符串、写 null 都不算合法 id
    const QList<QJsonValue> invalidIds{QJsonValue(0), QJsonValue(-1), QJsonValue(1.5),
                                       QJsonValue(QStringLiteral("7")),
                                       QJsonValue(QJsonValue::Null)};
    for (const QJsonValue& id : invalidIds)
    {
        QJsonObject envelope = validRequestEnvelope();
        envelope.insert(QStringLiteral("id"), id);
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 键缺失是另一条路径（不是写 null）：QJsonValue() 构造的是 null，因此这里用 remove
    QJsonObject absentId = validRequestEnvelope();
    absentId.remove(QStringLiteral("id"));
    QByteArray absentBuffer = makeFrame(jsonPayload(absentId));
    Message absentDecoded = sentinelMessage();
    QCOMPARE(codec().decode(absentBuffer, &absentDecoded), FrameCodec::Result::BadEnvelope);
    QVERIFY(sameMessage(sentinelMessage(), absentDecoded));

    // 超出 qint32 的正整数：2147483648 与 1e100 必须挡在 readPositiveId 的范围检查里，
    // 否则 static_cast<qint32> 越界是未定义行为（JSON 数字本身是 double）
    for (const double id : {2147483648.0, 1e100})
    {
        QJsonObject envelope = validRequestEnvelope();
        envelope.insert(QStringLiteral("id"), id);
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 合法 id 的上下界：1 与 qint32 上限都能解出
    for (const qint32 id : {qint32(1), std::numeric_limits<qint32>::max()})
    {
        QJsonObject envelope = validRequestEnvelope();
        envelope.insert(QStringLiteral("id"), id);
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message decoded;
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
        QCOMPARE(decoded.id, id);
    }
}

void WidgetCodecTest::responseIdNotCorrelated()
{
    // 编解码器不持有「待响应请求」表：id 与调用方记的号不一致也照样解出，
    // 由调用方自己比对（契约只要求响应原样带回 id）
    const Message response = FrameCodec::response(999, QJsonValue(QStringLiteral("done")));
    QByteArray buffer = codec().encode(response);
    Message decoded;
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.type, MessageType::Response);
    QCOMPARE(decoded.id, 999);
    QCOMPARE(decoded.result.toString(), QStringLiteral("done"));

    // 反过来说，响应缺 id 就不合法：id 必须原样带回，不能省
    QJsonObject missingId{{QStringLiteral("v"), kProtocolVersion},
                          {QStringLiteral("type"), QStringLiteral("response")},
                          {QStringLiteral("ok"), true}};
    QByteArray missingIdBuffer = makeFrame(jsonPayload(missingId));
    Message missingIdDecoded = sentinelMessage();
    QCOMPARE(codec().decode(missingIdBuffer, &missingIdDecoded), FrameCodec::Result::BadEnvelope);
    QVERIFY(sameMessage(sentinelMessage(), missingIdDecoded));

    // 成功响应缺 result 时按 null 处理
    const QJsonObject okWithoutResult{{QStringLiteral("v"), kProtocolVersion},
                                      {QStringLiteral("type"), QStringLiteral("response")},
                                      {QStringLiteral("id"), 5},
                                      {QStringLiteral("ok"), true}};
    QByteArray okBuffer = makeFrame(jsonPayload(okWithoutResult));
    QCOMPARE(codec().decode(okBuffer, &decoded), FrameCodec::Result::Ok);
    QVERIFY(decoded.ok);
    QCOMPARE(decoded.result, QJsonValue());
}

void WidgetCodecTest::responseErrorCodeRequired()
{
    // error 缺失、error 不是对象、code 缺失、code 不是字符串：全部 BadEnvelope
    const QList<QJsonObject> invalid{
        QJsonObject{{QStringLiteral("v"), kProtocolVersion},
                    {QStringLiteral("type"), QStringLiteral("response")},
                    {QStringLiteral("id"), 8},
                    {QStringLiteral("ok"), false}},
        QJsonObject{{QStringLiteral("v"), kProtocolVersion},
                    {QStringLiteral("type"), QStringLiteral("response")},
                    {QStringLiteral("id"), 8},
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QStringLiteral("boom")}},
        QJsonObject{{QStringLiteral("v"), kProtocolVersion},
                    {QStringLiteral("type"), QStringLiteral("response")},
                    {QStringLiteral("id"), 8},
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QJsonObject{}}},
        QJsonObject{{QStringLiteral("v"), kProtocolVersion},
                    {QStringLiteral("type"), QStringLiteral("response")},
                    {QStringLiteral("id"), 8},
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), 3}}}},
    };
    for (const QJsonObject& envelope : invalid)
    {
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // ok 必须是 bool：写 null 或写字符串都不合法
    for (const QJsonValue& ok : {QJsonValue(QJsonValue::Null), QJsonValue(QStringLiteral("true"))})
    {
        QJsonObject envelope{{QStringLiteral("v"), kProtocolVersion},
                             {QStringLiteral("type"), QStringLiteral("response")},
                             {QStringLiteral("id"), 8},
                             {QStringLiteral("ok"), ok}};
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 键缺失是另一条路径（不是写 null）：QJsonValue() 构造的是 null，这里必须 remove
    QJsonObject absentOk{{QStringLiteral("v"), kProtocolVersion},
                         {QStringLiteral("type"), QStringLiteral("response")},
                         {QStringLiteral("id"), 8}};
    QByteArray absentBuffer = makeFrame(jsonPayload(absentOk));
    Message absentDecoded = sentinelMessage();
    QCOMPARE(codec().decode(absentBuffer, &absentDecoded), FrameCodec::Result::BadEnvelope);
    QVERIFY(sameMessage(sentinelMessage(), absentDecoded));
}

void WidgetCodecTest::unknownErrorCodeAccepted()
{
    const QJsonObject envelope{
        {QStringLiteral("v"), kProtocolVersion},
        {QStringLiteral("type"), QStringLiteral("response")},
        {QStringLiteral("id"), 8},
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"),
         QJsonObject{{QStringLiteral("code"), QStringLiteral("quota_exceeded")},
                     {QStringLiteral("message"), QStringLiteral("明天再来")}}}};
    QByteArray buffer = makeFrame(jsonPayload(envelope));
    Message decoded;
    // 不认识的错误码不是信封错误：按 internal 接受，避免因为新增码就断开连接
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QVERIFY(!decoded.ok);
    QCOMPARE(decoded.errorCode, errorCodeName(ErrorCode::Internal));
    QCOMPARE(decoded.errorMessage, QStringLiteral("明天再来"));
}

void WidgetCodecTest::eventWithIdRejected()
{
    // 事件带 id（哪怕是 0 或 null）一律 BadEnvelope
    const QList<QJsonValue> ids{QJsonValue(0), QJsonValue(12), QJsonValue(QJsonValue::Null)};
    for (const QJsonValue& id : ids)
    {
        QJsonObject envelope = validEventEnvelope();
        envelope.insert(QStringLiteral("id"), id);
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message decoded = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::BadEnvelope);
        QVERIFY(sameMessage(sentinelMessage(), decoded));
    }

    // 不带 id 的合法事件：id 恒为 0
    QByteArray buffer = makeFrame(jsonPayload(validEventEnvelope()));
    Message decoded;
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.type, MessageType::Event);
    QCOMPARE(decoded.id, 0);
    QCOMPARE(decoded.method, QStringLiteral("host.error"));
    QVERIFY(decoded.params.isEmpty());
}

void WidgetCodecTest::unknownMethodKept()
{
    QJsonObject envelope = validRequestEnvelope();
    envelope.insert(QStringLiteral("method"), QStringLiteral("widget.nope"));
    QByteArray buffer = makeFrame(jsonPayload(envelope));
    Message decoded;
    // 解码阶段不能丢掉未知方法：调用方要靠原文回 unknown_method
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.method, QStringLiteral("widget.nope"));
    QVERIFY(!my_dock::widgets::parseMethod(decoded.method, nullptr));

    // 空方法名不算「未知方法」，而是信封不合法
    QJsonObject emptyMethod = validRequestEnvelope();
    emptyMethod.insert(QStringLiteral("method"), QString());
    QByteArray emptyBuffer = makeFrame(jsonPayload(emptyMethod));
    QCOMPARE(codec().decode(emptyBuffer, &decoded), FrameCodec::Result::BadEnvelope);
}

void WidgetCodecTest::paramsMustBeObject()
{
    // 缺省 params 视为 {}
    QByteArray absentBuffer = makeFrame(jsonPayload(validRequestEnvelope()));
    Message decoded;
    QCOMPARE(codec().decode(absentBuffer, &decoded), FrameCodec::Result::Ok);
    QVERIFY(decoded.params.isEmpty());

    // 显式 {} 也合法
    QJsonObject explicitEmpty = validRequestEnvelope();
    explicitEmpty.insert(QStringLiteral("params"), QJsonObject{});
    QByteArray emptyBuffer = makeFrame(jsonPayload(explicitEmpty));
    QCOMPARE(codec().decode(emptyBuffer, &decoded), FrameCodec::Result::Ok);
    QVERIFY(decoded.params.isEmpty());

    // 存在但不是对象：数组、null、字符串都按信封不合法处理
    for (const QJsonValue& params : {QJsonValue(QJsonArray{1, 2}), QJsonValue(QJsonValue::Null),
                                     QJsonValue(7), QJsonValue(QStringLiteral("{}"))})
    {
        QJsonObject envelope = validRequestEnvelope();
        envelope.insert(QStringLiteral("params"), params);
        QByteArray buffer = makeFrame(jsonPayload(envelope));
        Message invalid = sentinelMessage();
        QCOMPARE(codec().decode(buffer, &invalid), FrameCodec::Result::BadEnvelope);
        QVERIFY(sameMessage(sentinelMessage(), invalid));
    }

    // 不认识的字段一律忽略：额外的顶层字段不影响解码
    QJsonObject extra = validRequestEnvelope();
    extra.insert(QStringLiteral("traceId"), QStringLiteral("abc"));
    extra.insert(QStringLiteral("result"), QJsonValue(true));
    extra.insert(QStringLiteral("ok"), QJsonValue(false));
    QByteArray extraBuffer = makeFrame(jsonPayload(extra));
    QCOMPARE(codec().decode(extraBuffer, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.type, MessageType::Request);
    QCOMPARE(decoded.method, QStringLiteral("widget.list"));
}

void WidgetCodecTest::utf8RoundTrip()
{
    const QJsonObject params{
        {QStringLiteral("标题"), QStringLiteral("时钟 ⏰")},
        {QStringLiteral("备注"), QStringLiteral("中文、emoji 🎉 与换行\n结束")},
        {QStringLiteral("嵌套"), QJsonObject{{QStringLiteral("键"), QStringLiteral("值 ✅")}}}};
    const Message original =
        FrameCodec::request(methodName(WidgetMethod::WidgetConfigure), 11, params);
    QByteArray buffer = codec().encode(original);

    // 负载按 UTF-8 原样携带，不是 \u 转义
    QVERIFY(buffer.contains(QStringLiteral("时钟 ⏰").toUtf8()));
    Message decoded;
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QCOMPARE(decoded.params.value(QStringLiteral("标题")).toString(),
             params.value(QStringLiteral("标题")).toString());
    QCOMPARE(decoded.params.value(QStringLiteral("备注")).toString(),
             params.value(QStringLiteral("备注")).toString());
    QCOMPARE(decoded.params.value(QStringLiteral("嵌套")).toObject(),
             params.value(QStringLiteral("嵌套")).toObject());
}

void WidgetCodecTest::maxPayloadRoundTrip()
{
    // 造一个负载恰好等于 kMaxFrameBytes 的帧：JSON 里全是 ASCII 字母，字符串每多一个
    // 字符负载就多一个字节，因此先量一次、再按差值补齐即可精确命中边界
    const qsizetype target = kMaxFrameBytes;
    QString text(target, QLatin1Char('a'));
    QJsonObject params{{QStringLiteral("text"), text}};
    Message message = FrameCodec::request(methodName(WidgetMethod::WidgetConfigure), 1, params);
    QByteArray frame = codec().encode(message);

    // 差值必须为负（信封本身占字节，负载一定超过 target）且缩小后仍为正数：
    // kMaxFrameBytes 将来调小或信封变长时，这里先失败，而不是让 resize 收到负长度
    const qsizetype delta = (kFrameHeaderBytes + target) - frame.size();
    QVERIFY(delta < 0 && text.size() + delta > 0);
    text.resize(text.size() + delta);
    params.insert(QStringLiteral("text"), text);
    message = FrameCodec::request(methodName(WidgetMethod::WidgetConfigure), 1, params);
    frame = codec().encode(message);

    // 边界：负载恰好 1 MiB 合法，整帧 = 8 字节帧头 + 1 MiB
    QCOMPARE(kFrameHeaderBytes, static_cast<qsizetype>(8));
    QCOMPARE(frame.size(), kFrameHeaderBytes + target);
    QCOMPARE(headerPayloadLength(frame), static_cast<quint32>(target));

    QByteArray buffer = frame;
    Message decoded;
    QCOMPARE(codec().decode(buffer, &decoded), FrameCodec::Result::Ok);
    QVERIFY(buffer.isEmpty());
    const QString decodedText = decoded.params.value(QStringLiteral("text")).toString();
    QCOMPARE(decodedText.size(), text.size());
    // 1 MiB 字符串只用 QVERIFY 比较：QCOMPARE 失败会把整串打进日志
    QVERIFY(decodedText == text);

    // 边界外一个字节即超限，且不需要真的构造负载
    QByteArray tooLarge = makeHeader(static_cast<quint32>(kMaxFrameBytes) + 1U);
    QCOMPARE(codec().decode(tooLarge, &decoded), FrameCodec::Result::FrameTooLarge);
}

QTEST_GUILESS_MAIN(WidgetCodecTest)
#include "tst_widgetcodec.moc"
