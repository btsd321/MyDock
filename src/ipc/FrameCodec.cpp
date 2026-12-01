/**
 * @file   FrameCodec.cpp
 * @brief  帧编解码器的实现：8 字节帧头、分帧、信封编解码与半包 / 粘包处理。
 *
 * @details
 * 解码顺序固定为：帧头完整 → magic → ver → flags → 负载上限 → 负载完整 → 负载非空 →
 * JSON → 信封。任何一步失败都立即返回，不做 magic 重同步。
 *
 * @note
 * - 成功路径（每帧都会走）**不记日志**：日志只出现在帧头、超限、坏 JSON、坏信封这几条
 *   失败路径上，避免正常通信把日志刷满。
 * - 帧头布局只有这一处实现：magic / ver / flags / payloadLen 的任何改动都必须同时改
 *   docs/ipc.md 与测试里的手工造帧，否则两端会错位。
 */

#include <QJsonDocument>
#include <QJsonParseError>
#include <QLoggingCategory>
#include <QtMath>
#include <limits>

#include "ipc/FrameCodec.hpp"

Q_LOGGING_CATEGORY(lcIpcCodec, "mydock.ipc.codec")

namespace my_dock::ipc
{
namespace
{
/**
 * @brief 信封校验的失败原因，只用于区分日志文本。
 */
enum class EnvelopeError : qint32
{
    None = 0,            ///< 校验通过
    UnsupportedVersion,  ///< `v` 缺失、不是数字或与协议版本不一致
    UnknownType,         ///< `type` 缺失或不是 `request` / `response` / `event`
    InvalidId,           ///< `id` 缺失、不是整数或不是正整数
    UnexpectedId,        ///< 事件带上了 `id`（事件必须没有 id）
    InvalidMethod,       ///< `method` 缺失或不是非空字符串
    InvalidParams,       ///< `params` 存在但不是 JSON 对象
    InvalidOk,           ///< 响应缺少 bool 类型的 `ok`
    InvalidError         ///< 失败响应缺少字符串类型的 `error.code`
};

/**
 * @brief 一帧的 8 字节固定头。
 */
struct FrameHeader
{
    quint8 magicFirst{0};      ///< 首字节，必须是 `'M'`
    quint8 magicSecond{0};     ///< 次字节，必须是 `'D'`
    quint8 version{0};         ///< `ver`：必须等于协议版本
    quint8 flags{0};           ///< `flags`：当前不压缩，必须为 0
    quint32 payloadLength{0};  ///< 负载长度（小端 uint32，只计 JSON 负载）
};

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

/**
 * @brief 读请求或事件共有的 `method` 与 `params`。
 * @param envelope 信封对象。
 * @param parsed 合法时写入方法与参数。
 * @return 两项都合法返回 `None`，否则返回第一个失败原因。
 */
EnvelopeError readMethodAndParams(const QJsonObject& envelope, Message* parsed)
{
    const EnvelopeError error = readMethod(envelope, &parsed->method);
    if (error != EnvelopeError::None)
    {
        return error;
    }
    return readParams(envelope, &parsed->params);
}

/**
 * @brief 读响应的 `ok` / `result` / `error` 字段。
 * @param envelope 信封对象。
 * @param knownErrorCodes 认识的错误码；空表示原文照留。
 * @param parsed 合法时写入响应字段。
 * @return 合法返回 `None`，否则返回 `InvalidOk` 或 `InvalidError`。
 * @note 不认识的错误码按 `internal` 接受并提示，不因此断开连接。
 */
EnvelopeError readResponseBody(const QJsonObject& envelope, const QStringList& knownErrorCodes,
                               Message* parsed)
{
    const QJsonValue okValue = envelope.value(QStringLiteral("ok"));
    if (!okValue.isBool())
    {
        return EnvelopeError::InvalidOk;
    }
    parsed->ok = okValue.toBool();

    if (parsed->ok)
    {
        // 成功响应的 result 可以是任意 JSON；缺省统一成 null，便于调用方判断
        const QJsonValue resultValue = envelope.value(QStringLiteral("result"));
        parsed->result = resultValue.isUndefined() ? QJsonValue(QJsonValue::Null) : resultValue;
        return EnvelopeError::None;
    }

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
    if (!knownErrorCodes.isEmpty() && !knownErrorCodes.contains(codeText))
    {
        qCWarning(lcIpcCodec) << "不认识的错误码，按 internal 处理:" << codeText;
        parsed->errorCode = errorInternal();
    }
    else
    {
        parsed->errorCode = codeText;
    }
    const QJsonValue messageValue = errorObject.value(QStringLiteral("message"));
    if (messageValue.isString())
    {
        parsed->errorMessage = messageValue.toString();
    }
    return EnvelopeError::None;
}

/**
 * @brief 校验信封 JSON 并还原成消息。
 * @param envelope 解析后的 JSON 对象。
 * @param options 编解码参数（协议版本与认识的错误码）。
 * @param message 校验通过时写入消息内容。
 * @return 校验通过返回 `None`；失败返回具体原因，`message` 不被修改。
 */
EnvelopeError messageFromEnvelope(const QJsonObject& envelope, const FrameCodec::Options& options,
                                  Message* message)
{
    // 版本不一致即不兼容：不降级、不猜测
    const QJsonValue version = envelope.value(QStringLiteral("v"));
    if (!version.isDouble() || version.toDouble() != static_cast<qreal>(options.protocolVersion))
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
        if (error == EnvelopeError::None)
        {
            error = readMethodAndParams(envelope, &parsed);
        }
    }
    else if (type == typeNameText(MessageType::Response))
    {
        parsed.type = MessageType::Response;
        error = readPositiveId(envelope, &parsed.id);
        if (error == EnvelopeError::None)
        {
            error = readResponseBody(envelope, options.knownErrorCodes, &parsed);
        }
    }
    else if (type == typeNameText(MessageType::Event))
    {
        parsed.type = MessageType::Event;
        // 事件必须没有 id：带了（哪怕是 null）就按信封不合法处理
        error = envelope.contains(QStringLiteral("id")) ? EnvelopeError::UnexpectedId
                                                        : readMethodAndParams(envelope, &parsed);
    }
    else
    {
        error = EnvelopeError::UnknownType;
    }

    if (error != EnvelopeError::None)
    {
        return error;
    }
    if (message != nullptr)
    {
        *message = parsed;
    }
    return EnvelopeError::None;
}

/**
 * @brief 取信封校验失败原因的可读文本。
 * @param error 失败原因。
 * @return 中文短语，只用于日志，不展示给用户。
 */
QString envelopeErrorReason(EnvelopeError error)
{
    switch (error)
    {
        case EnvelopeError::None:
            return QStringLiteral("无错误");
        case EnvelopeError::UnsupportedVersion:
            return QStringLiteral("协议版本 v 缺失或与约定版本不一致");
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

/**
 * @brief 解析缓冲区头部的 8 字节帧头。
 * @param buffer 至少 `kFrameHeaderBytes` 字节的接收缓冲区。
 * @return 帧头各字段（不做合法性判断）。
 */
FrameHeader readFrameHeader(const QByteArray& buffer)
{
    const auto* bytes = reinterpret_cast<const uchar*>(buffer.constData());
    FrameHeader parsed;
    parsed.magicFirst = bytes[0];
    parsed.magicSecond = bytes[1];
    parsed.version = bytes[2];
    parsed.flags = bytes[3];
    parsed.payloadLength = static_cast<quint32>(bytes[4]) | (static_cast<quint32>(bytes[5]) << 8) |
                           (static_cast<quint32>(bytes[6]) << 16) |
                           (static_cast<quint32>(bytes[7]) << 24);
    return parsed;
}

/**
 * @brief 校验帧头的 magic / ver / flags，失败时记日志。
 * @param header 帧头字段。
 * @param protocolVersion 约定的协议版本。
 * @return 合法返回 true。
 */
bool validateFrameHeader(const FrameHeader& header, qint32 protocolVersion)
{
    if (header.magicFirst != kFrameMagicFirst || header.magicSecond != kFrameMagicSecond)
    {
        qCWarning(lcIpcCodec) << "帧头 magic 不匹配: 期望 'M' 'D'，实际" << header.magicFirst
                              << header.magicSecond;
        return false;
    }
    if (header.version != static_cast<quint8>(protocolVersion))
    {
        qCWarning(lcIpcCodec) << "帧头版本不兼容: 期望" << protocolVersion << "实际"
                              << header.version;
        return false;
    }
    // 当前不压缩：flags 必须为 0。已知位（bit0 压缩）与未定义位都拒绝，日志里区分两种情况
    if (header.flags != 0)
    {
        const quint8 unknownBits =
            static_cast<quint8>(header.flags & static_cast<quint8>(~kFrameFlagKnownMask));
        if (unknownBits != 0)
        {
            qCWarning(lcIpcCodec) << "帧头 flags 含未定义位:" << header.flags;
        }
        else
        {
            qCWarning(lcIpcCodec) << "帧头 flags 非零，当前不支持压缩:" << header.flags;
        }
        return false;
    }
    return true;
}

/**
 * @brief 把一条消息转成信封 JSON 对象。
 * @param message 待编码消息，按 `type` 只写出该类型有效的字段。
 * @param protocolVersion 写入 `v` 的协议版本。
 * @return 信封对象。
 */
QJsonObject envelopeFromMessage(const Message& message, qint32 protocolVersion)
{
    QJsonObject envelope;
    envelope.insert(QStringLiteral("v"), protocolVersion);
    envelope.insert(QStringLiteral("type"), typeNameText(message.type));

    switch (message.type)
    {
        case MessageType::Request:
            envelope.insert(QStringLiteral("id"), message.id);
            envelope.insert(QStringLiteral("method"), message.method);
            envelope.insert(QStringLiteral("params"), message.params);
            break;
        case MessageType::Response:
            envelope.insert(QStringLiteral("id"), message.id);
            envelope.insert(QStringLiteral("ok"), message.ok);
            if (message.ok)
            {
                envelope.insert(QStringLiteral("result"), message.result);
            }
            else
            {
                QJsonObject error;
                error.insert(QStringLiteral("code"), message.errorCode);
                // message 只用于日志，空说明就不写，省掉无意义的空串
                if (!message.errorMessage.isEmpty())
                {
                    error.insert(QStringLiteral("message"), message.errorMessage);
                }
                envelope.insert(QStringLiteral("error"), error);
            }
            break;
        case MessageType::Event:
            envelope.insert(QStringLiteral("method"), message.method);
            envelope.insert(QStringLiteral("params"), message.params);
            break;
    }
    return envelope;
}
}  // namespace

FrameCodec::FrameCodec(const Options& options) : m_options(options)
{
}

const FrameCodec::Options& FrameCodec::options() const
{
    return m_options;
}

QByteArray FrameCodec::encode(const Message& message) const
{
    const QByteArray payload =
        QJsonDocument(envelopeFromMessage(message, m_options.protocolVersion))
            .toJson(QJsonDocument::Compact);
    // 小端手写而不是 memcpy：字节序与平台无关，用例也能独立核对帧头这几个字节
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray frame;
    frame.reserve(kFrameHeaderBytes + payload.size());
    frame.append(static_cast<char>(kFrameMagicFirst));
    frame.append(static_cast<char>(kFrameMagicSecond));
    frame.append(static_cast<char>(static_cast<quint8>(m_options.protocolVersion)));
    frame.append(static_cast<char>(quint8{0}));  // flags：当前不压缩，发送方必须写 0
    frame.append(static_cast<char>(length & 0xFFU));
    frame.append(static_cast<char>((length >> 8) & 0xFFU));
    frame.append(static_cast<char>((length >> 16) & 0xFFU));
    frame.append(static_cast<char>((length >> 24) & 0xFFU));
    frame.append(payload);
    return frame;
}

FrameCodec::Result FrameCodec::decode(QByteArray& buffer, Message* message) const
{
    if (buffer.size() < kFrameHeaderBytes)
    {
        // 帧头都没收全：一个字节都不动，等下一次拼
        return Result::NeedMoreData;
    }
    const FrameHeader header = readFrameHeader(buffer);
    if (!validateFrameHeader(header, m_options.protocolVersion))
    {
        return Result::BadHeader;
    }

    // 负载上限只针对负载长度，与 8 字节帧头无关
    if (header.payloadLength > static_cast<quint64>(m_options.maxPayloadBytes))
    {
        qCWarning(lcIpcCodec) << "帧负载超限:" << header.payloadLength << "字节，上限"
                              << m_options.maxPayloadBytes;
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
        qCWarning(lcIpcCodec) << "帧负载长度为 0，不可能是合法信封";
        return Result::BadEnvelope;
    }

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(
        buffer.mid(kFrameHeaderBytes, static_cast<qsizetype>(header.payloadLength)), &parseError);
    if (parseError.error != QJsonParseError::NoError)
    {
        qCWarning(lcIpcCodec) << "帧 JSON 解析失败:" << parseError.errorString() << "偏移"
                              << parseError.offset;
        return Result::BadJson;
    }
    if (!document.isObject())
    {
        qCWarning(lcIpcCodec) << "帧 JSON 顶层不是对象";
        return Result::BadEnvelope;
    }

    Message decoded;
    const EnvelopeError envelopeError = messageFromEnvelope(document.object(), m_options, &decoded);
    if (envelopeError != EnvelopeError::None)
    {
        qCWarning(lcIpcCodec) << "信封不合法:" << envelopeErrorReason(envelopeError);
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

Message FrameCodec::request(const QString& method, qint32 id, const QJsonObject& params)
{
    // id 是发送方自增正整数：本地传错时在 debug 下立刻暴露，线上仍由接收侧的信封校验兜底
    Q_ASSERT(id >= 1);
    Message message;
    message.type = MessageType::Request;
    message.id = id;
    message.method = method;
    message.params = params;
    return message;
}

Message FrameCodec::response(qint32 id, const QJsonValue& result)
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

Message FrameCodec::errorResponse(qint32 id, const QString& code, QStringView errorMessage)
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

Message FrameCodec::event(const QString& method, const QJsonObject& params)
{
    Message message;
    message.type = MessageType::Event;
    message.id = 0;
    message.method = method;
    message.params = params;
    return message;
}
}  // namespace my_dock::ipc
