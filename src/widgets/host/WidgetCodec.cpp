/**
 * @file   WidgetCodec.cpp
 * @brief  `WidgetCodec` 的实现：8 字节帧头、分帧、信封编解码与半包 / 粘包处理。
 *
 * @details
 * 帧格式为「8 字节固定头 + UTF-8 紧凑 JSON 负载」，帧头布局为
 * magic `MD`(2) + 协议版本(1) + flags(1) + 负载长度小端 uint32(4)，长度只计负载、
 * 不含 8 字节帧头（契约 [docs/widget-host.md] §3）。解码遵循三条约定：
 * - 数据不足（帧头或负载不完整）返回 `NeedMoreData`，**不修改**缓冲区与输出消息，
 *   等下一次 `readyRead` 再拼；
 * - 帧头不合法（magic / 版本 / flags）返回 `BadHeader`，超限、坏 JSON、坏信封分别返回
 *   `FrameTooLarge` / `BadJson` / `BadEnvelope`；编解码器只报告原因，不断开连接；
 * - 解码成功才消费缓冲区：粘包时一次只解一帧，剩余字节留给下一次调用。
 *
 * @note
 * - 成功路径（每帧都会走）**不记日志**：日志只出现在帧头、超限、坏 JSON、坏信封这几条
 *   失败路径上，避免正常通信把日志刷满。
 * - 所有函数无状态，可在任意线程调用（缓冲区由调用方独占）。
 * - 失败时不消费缓冲区：调用方拿到非 `Ok` 后必须断开，粘在缓冲区里的半帧没有意义。
 */

#include <QJsonDocument>
#include <QJsonParseError>
#include <QLoggingCategory>
#include <QtMath>
#include <limits>

#include "widgets/host/WidgetCodec.hpp"
#include "widgets/host/WidgetProtocol.hpp"

Q_LOGGING_CATEGORY(lcWidgetCodec, "mydock.widgets.codec")

namespace my_dock::widgets::detail
{
namespace
{
/**
 * @brief 取 `type` 字段的线上取值。
 * @param type 消息类型。
 * @return `request` / `response` / `event`。
 */
QString typeNameText(MessageType type)
{
    switch (type)
    {
        case MessageType::Request:
            return QStringLiteral("request");
        case MessageType::Response:
            return QStringLiteral("response");
        case MessageType::Event:
            return QStringLiteral("event");
    }
    return QString();
}

/**
 * @brief 读信封的 `id` 字段。
 * @param envelope 信封对象。
 * @param id 合法时写入 id。
 * @return 合法（正整数且能放进 `qint32`）返回 `None`，否则返回 `InvalidId`。
 * @note 必须是整数：`1.5` 这类值不算合法 id，不做静默截断。
 */
EnvelopeError readPositiveId(const QJsonObject& envelope, qint32* id)
{
    const QJsonValue value = envelope.value(QStringLiteral("id"));
    if (!value.isDouble())
    {
        return EnvelopeError::InvalidId;
    }
    const qreal number = value.toDouble();
    // NaN、无穷与越界都挡在这里：越界的 static_cast<qint32> 是未定义行为
    if (!qIsFinite(number) || number < 1.0 ||
        number > static_cast<qreal>(std::numeric_limits<qint32>::max()))
    {
        return EnvelopeError::InvalidId;
    }
    const qint32 candidate = static_cast<qint32>(number);
    if (static_cast<qreal>(candidate) != number)
    {
        return EnvelopeError::InvalidId;
    }
    *id = candidate;
    return EnvelopeError::None;
}

/**
 * @brief 读信封的 `method` 字段。
 * @param envelope 信封对象。
 * @param method 合法时写入方法原文。
 * @return `method` 是非空字符串返回 `None`，否则返回 `InvalidMethod`。
 * @note 保留原文而不转枚举：不认识的方法要能回 `unknown_method`。
 */
EnvelopeError readMethod(const QJsonObject& envelope, QString* method)
{
    const QJsonValue value = envelope.value(QStringLiteral("method"));
    if (!value.isString())
    {
        return EnvelopeError::InvalidMethod;
    }
    const QString text = value.toString();
    if (text.isEmpty())
    {
        return EnvelopeError::InvalidMethod;
    }
    *method = text;
    return EnvelopeError::None;
}

/**
 * @brief 读信封的 `params` 字段。
 * @param envelope 信封对象。
 * @param params 合法时写入参数对象。
 * @return 缺省（视为 `{}`）或对象返回 `None`；存在但不是对象返回 `InvalidParams`。
 * @note 显式写 `"params": null` 也按类型错误处理：缺省与写 null 不是一回事。
 */
EnvelopeError readParams(const QJsonObject& envelope, QJsonObject* params)
{
    const QString key = QStringLiteral("params");
    if (!envelope.contains(key))
    {
        *params = QJsonObject();
        return EnvelopeError::None;
    }
    const QJsonValue value = envelope.value(key);
    if (!value.isObject())
    {
        return EnvelopeError::InvalidParams;
    }
    *params = value.toObject();
    return EnvelopeError::None;
}
}  // namespace

QByteArray frameFromPayload(const QByteArray& payload)
{
    // 小端手写而不是 memcpy：字节序与平台无关，用例也能独立核对帧头这几个字节
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray frame;
    frame.reserve(kFrameHeaderBytes + payload.size());
    frame.append(static_cast<char>(kFrameMagicFirst));
    frame.append(static_cast<char>(kFrameMagicSecond));
    frame.append(static_cast<char>(static_cast<quint8>(kProtocolVersion)));
    frame.append(static_cast<char>(quint8{0}));  // flags：当前不压缩，发送方必须写 0
    frame.append(static_cast<char>(length & 0xFFU));
    frame.append(static_cast<char>((length >> 8) & 0xFFU));
    frame.append(static_cast<char>((length >> 16) & 0xFFU));
    frame.append(static_cast<char>((length >> 24) & 0xFFU));
    frame.append(payload);
    return frame;
}

FrameHeaderParse readFrameHeader(const QByteArray& buffer, FrameHeader* header)
{
    if (buffer.size() < kFrameHeaderBytes)
    {
        return FrameHeaderParse::TooShort;
    }

    const auto* bytes = reinterpret_cast<const uchar*>(buffer.constData());
    FrameHeader parsed;
    parsed.magicFirst = bytes[0];
    parsed.magicSecond = bytes[1];
    parsed.version = bytes[2];
    parsed.flags = bytes[3];
    parsed.payloadLength = static_cast<quint32>(bytes[4]) | (static_cast<quint32>(bytes[5]) << 8) |
                           (static_cast<quint32>(bytes[6]) << 16) |
                           (static_cast<quint32>(bytes[7]) << 24);
    if (header != nullptr)
    {
        // 非法帧头也写出去：调用方要在日志里写清哪个字段不对
        *header = parsed;
    }

    if (parsed.magicFirst != kFrameMagicFirst || parsed.magicSecond != kFrameMagicSecond)
    {
        return FrameHeaderParse::BadMagic;
    }
    if (parsed.version != static_cast<quint8>(kProtocolVersion))
    {
        return FrameHeaderParse::BadVersion;
    }
    // 当前不压缩：flags 必须为 0。已知位（bit0 压缩）与未定义位都拒绝；
    // 具体是哪一种由 decode() 记日志时区分，这里只报「flags 不合法」
    if (parsed.flags != 0)
    {
        return FrameHeaderParse::BadFlags;
    }
    return FrameHeaderParse::Ok;
}

QJsonObject envelopeFromMessage(const Message& message)
{
    QJsonObject envelope;
    envelope.insert(QStringLiteral("v"), kProtocolVersion);

    switch (message.type)
    {
        case MessageType::Request:
            envelope.insert(QStringLiteral("type"), typeNameText(MessageType::Request));
            envelope.insert(QStringLiteral("id"), message.id);
            envelope.insert(QStringLiteral("method"), message.method);
            envelope.insert(QStringLiteral("params"), message.params);
            break;
        case MessageType::Response:
            envelope.insert(QStringLiteral("type"), typeNameText(MessageType::Response));
            envelope.insert(QStringLiteral("id"), message.id);
            envelope.insert(QStringLiteral("ok"), message.ok);
            if (message.ok)
            {
                envelope.insert(QStringLiteral("result"), message.result);
            }
            else
            {
                QJsonObject error;
                error.insert(QStringLiteral("code"), errorCodeName(message.errorCode));
                // message 只用于日志，空说明就不写，省掉无意义的空串
                if (!message.errorMessage.isEmpty())
                {
                    error.insert(QStringLiteral("message"), message.errorMessage);
                }
                envelope.insert(QStringLiteral("error"), error);
            }
            break;
        case MessageType::Event:
            envelope.insert(QStringLiteral("type"), typeNameText(MessageType::Event));
            envelope.insert(QStringLiteral("method"), message.method);
            envelope.insert(QStringLiteral("params"), message.params);
            break;
    }
    return envelope;
}

EnvelopeError messageFromEnvelope(const QJsonObject& envelope, Message* message)
{
    // 版本不一致即不兼容（契约 §3），不降级、不猜测
    const QJsonValue version = envelope.value(QStringLiteral("v"));
    if (!version.isDouble() || version.toDouble() != static_cast<qreal>(kProtocolVersion))
    {
        return EnvelopeError::UnsupportedVersion;
    }

    const QJsonValue typeValue = envelope.value(QStringLiteral("type"));
    if (!typeValue.isString())
    {
        return EnvelopeError::UnknownType;
    }
    const QString type = typeValue.toString();

    // 只写局部变量：任何一步校验失败都直接返回，调用方的 Message 保持原样
    Message parsed;
    EnvelopeError error = EnvelopeError::None;
    if (type == typeNameText(MessageType::Request))
    {
        parsed.type = MessageType::Request;
        error = readPositiveId(envelope, &parsed.id);
        if (error != EnvelopeError::None)
        {
            return error;
        }
        error = readMethod(envelope, &parsed.method);
        if (error != EnvelopeError::None)
        {
            return error;
        }
        error = readParams(envelope, &parsed.params);
        if (error != EnvelopeError::None)
        {
            return error;
        }
    }
    else if (type == typeNameText(MessageType::Response))
    {
        parsed.type = MessageType::Response;
        error = readPositiveId(envelope, &parsed.id);
        if (error != EnvelopeError::None)
        {
            return error;
        }

        const QJsonValue okValue = envelope.value(QStringLiteral("ok"));
        if (!okValue.isBool())
        {
            return EnvelopeError::InvalidOk;
        }
        parsed.ok = okValue.toBool();

        if (parsed.ok)
        {
            // 成功响应的 result 可以是任意 JSON；缺省统一成 null，便于调用方判断
            const QJsonValue resultValue = envelope.value(QStringLiteral("result"));
            parsed.result = resultValue.isUndefined() ? QJsonValue(QJsonValue::Null) : resultValue;
        }
        else
        {
            const QJsonValue errorValue = envelope.value(QStringLiteral("error"));
            if (!errorValue.isObject())
            {
                return EnvelopeError::InvalidError;
            }
            const QJsonObject errorObject = errorValue.toObject();
            const QJsonValue codeValue = errorObject.value(QStringLiteral("code"));
            if (!codeValue.isString())
            {
                return EnvelopeError::InvalidError;
            }
            const QString codeText = codeValue.toString();
            if (!parseErrorCode(codeText, &parsed.errorCode))
            {
                // 不认识的错误码按 internal 接受并提示，不因此断开（parseErrorCode 注释）
                qCWarning(lcWidgetCodec) << "不认识的错误码，按 internal 处理:" << codeText;
                parsed.errorCode = ErrorCode::Internal;
            }
            const QJsonValue messageValue = errorObject.value(QStringLiteral("message"));
            if (messageValue.isString())
            {
                parsed.errorMessage = messageValue.toString();
            }
        }
    }
    else if (type == typeNameText(MessageType::Event))
    {
        parsed.type = MessageType::Event;
        // 事件必须没有 id：带了（哪怕是 null）就按信封不合法处理
        if (envelope.contains(QStringLiteral("id")))
        {
            return EnvelopeError::UnexpectedId;
        }
        error = readMethod(envelope, &parsed.method);
        if (error != EnvelopeError::None)
        {
            return error;
        }
        error = readParams(envelope, &parsed.params);
        if (error != EnvelopeError::None)
        {
            return error;
        }
    }
    else
    {
        return EnvelopeError::UnknownType;
    }

    if (message != nullptr)
    {
        *message = parsed;
    }
    return EnvelopeError::None;
}

QString envelopeErrorReason(EnvelopeError error)
{
    switch (error)
    {
        case EnvelopeError::None:
            return QStringLiteral("无错误");
        case EnvelopeError::UnsupportedVersion:
            return QStringLiteral("协议版本 v 缺失或与 kProtocolVersion 不一致");
        case EnvelopeError::UnknownType:
            return QStringLiteral("type 不是 request / response / event");
        case EnvelopeError::InvalidId:
            return QStringLiteral("id 缺失或不是正整数");
        case EnvelopeError::UnexpectedId:
            return QStringLiteral("事件带了 id");
        case EnvelopeError::InvalidMethod:
            return QStringLiteral("method 缺失或不是非空字符串");
        case EnvelopeError::InvalidParams:
            return QStringLiteral("params 不是 JSON 对象");
        case EnvelopeError::InvalidOk:
            return QStringLiteral("响应缺少 bool 类型的 ok");
        case EnvelopeError::InvalidError:
            return QStringLiteral("失败响应缺少字符串类型的 error.code");
    }
    return QStringLiteral("未知的信封错误");
}
}  // namespace my_dock::widgets::detail

namespace my_dock::widgets
{
QByteArray WidgetCodec::encode(const Message& message)
{
    const QJsonObject envelope = detail::envelopeFromMessage(message);
    const QByteArray payload = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
    return detail::frameFromPayload(payload);
}

WidgetCodec::Result WidgetCodec::decode(QByteArray& buffer, Message* message)
{
    // 顺序按契约：帧头完整 → magic → ver → flags → 负载上限 → 负载完整 →
    // 负载非空 → JSON → 信封。任何一步失败都立即返回，不做 magic 重同步
    detail::FrameHeader header;
    switch (detail::readFrameHeader(buffer, &header))
    {
        case detail::FrameHeaderParse::TooShort:
            // 帧头都没收全：一个字节都不动，等下一次拼
            return Result::NeedMoreData;
        case detail::FrameHeaderParse::BadMagic:
            qCWarning(lcWidgetCodec) << "帧头 magic 不匹配: 期望 'M' 'D'，实际" << header.magicFirst
                                     << header.magicSecond;
            return Result::BadHeader;
        case detail::FrameHeaderParse::BadVersion:
            qCWarning(lcWidgetCodec)
                << "帧头版本不兼容: 期望" << kProtocolVersion << "实际" << header.version;
            return Result::BadHeader;
        case detail::FrameHeaderParse::BadFlags:
        {
            const quint8 unknownBits =
                static_cast<quint8>(header.flags & static_cast<quint8>(~kFrameFlagKnownMask));
            if (unknownBits != 0)
            {
                qCWarning(lcWidgetCodec) << "帧头 flags 含未定义位:" << header.flags;
            }
            else
            {
                qCWarning(lcWidgetCodec) << "帧头 flags 非零，当前不支持压缩:" << header.flags;
            }
            return Result::BadHeader;
        }
        case detail::FrameHeaderParse::Ok:
            break;
    }

    // 负载上限只针对负载长度，与 8 字节帧头无关
    if (header.payloadLength > static_cast<quint32>(kMaxFrameBytes))
    {
        qCWarning(lcWidgetCodec) << "帧负载超限:" << header.payloadLength << "字节，上限"
                                 << kMaxFrameBytes;
        return Result::FrameTooLarge;
    }

    const qsizetype frameBytes = kFrameHeaderBytes + static_cast<qsizetype>(header.payloadLength);
    if (buffer.size() < frameBytes)
    {
        // 半包：负载还没收全，缓冲区与输出消息都保持原样
        return Result::NeedMoreData;
    }
    if (header.payloadLength == 0)
    {
        qCWarning(lcWidgetCodec) << "帧负载长度为 0，不可能是合法信封";
        return Result::BadEnvelope;
    }

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(
        buffer.mid(kFrameHeaderBytes, static_cast<qsizetype>(header.payloadLength)), &parseError);
    if (parseError.error != QJsonParseError::NoError)
    {
        qCWarning(lcWidgetCodec) << "帧 JSON 解析失败:" << parseError.errorString() << "偏移"
                                 << parseError.offset;
        return Result::BadJson;
    }
    if (!document.isObject())
    {
        qCWarning(lcWidgetCodec) << "帧 JSON 顶层不是对象";
        return Result::BadEnvelope;
    }

    Message decoded;
    const detail::EnvelopeError envelopeError =
        detail::messageFromEnvelope(document.object(), &decoded);
    if (envelopeError != detail::EnvelopeError::None)
    {
        qCWarning(lcWidgetCodec) << "信封不合法:" << detail::envelopeErrorReason(envelopeError);
        return Result::BadEnvelope;
    }

    // 等到确认这一帧完全合法才消费：粘包时只吃掉自己的字节，其余留给下一次
    buffer.remove(0, frameBytes);
    if (message != nullptr)
    {
        *message = decoded;
    }
    return Result::Ok;
}

Message WidgetCodec::request(WidgetMethod method, qint32 id, const QJsonObject& params)
{
    // id 是发送方自增正整数（契约 §3）：本地传错时在 debug 下立刻暴露，
    // 线上仍由接收侧的信封校验兜底（release 下该断言不生效）
    Q_ASSERT(id >= 1);
    Message message;
    message.type = MessageType::Request;
    message.id = id;
    message.method = methodName(method);
    message.params = params;
    return message;
}

Message WidgetCodec::response(qint32 id, const QJsonValue& result)
{
    // 响应必须原样带回请求的正整数 id，否则接收侧会按信封不合法断开
    Q_ASSERT(id >= 1);
    Message message;
    message.type = MessageType::Response;
    message.id = id;
    message.ok = true;
    message.result = result;
    return message;
}

Message WidgetCodec::errorResponse(qint32 id, ErrorCode code, QStringView errorMessage)
{
    // 失败响应与成功响应一样要带回请求的 id
    Q_ASSERT(id >= 1);
    Message message;
    message.type = MessageType::Response;
    message.id = id;
    message.ok = false;
    message.errorCode = code;
    message.errorMessage = errorMessage.toString();
    return message;
}

Message WidgetCodec::event(WidgetMethod method, const QJsonObject& params)
{
    Message message;
    message.type = MessageType::Event;
    message.id = 0;
    message.method = methodName(method);
    message.params = params;
    return message;
}
}  // namespace my_dock::widgets
