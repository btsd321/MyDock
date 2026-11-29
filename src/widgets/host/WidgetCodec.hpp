/**
 * @file   WidgetCodec.hpp
 * @brief  小部件 IPC 编解码器的内部辅助：8 字节帧头处理与信封 ↔ JSON 转换。
 *
 * @details
 * `WidgetCodec` 的公共接口在 [WidgetProtocol.hpp](WidgetProtocol.hpp) 里（契约头文件，
 * 由 Lead 维护），本文件只放实现细节，供 `WidgetCodec.cpp` 与同目标的测试使用：
 * - `detail::frameFromPayload()` / `detail::readFrameHeader()`：8 字节固定帧头的写入与
 *   解析。帧头布局为 magic `MD`(2) + 协议版本(1) + flags(1) + 负载长度小端 uint32(4)，
 *   长度只计 JSON 负载，不含帧头；
 * - `detail::envelopeFromMessage()` / `detail::messageFromEnvelope()`：`Message` 与信封
 *   JSON 的双向转换，以及信封字段的逐项校验（契约 [docs/widget-host.md] §3）；
 * - `detail::envelopeErrorReason()`：把校验失败原因转成可读文本，只用于失败路径记日志。
 *
 * @note
 * - 这里的符号都挂在 `detail` 命名空间下，表示**不属于契约**：其他模块请用
 *   `WidgetProtocol.hpp` 的 `WidgetCodec` 静态函数，不要直接依赖本文件。
 * - 只依赖 QtCore，可无 GUI 单测。
 * - 帧头布局只有这一处实现：magic / ver / flags / payloadLen 的任何改动都必须同时改
 *   `WidgetCodec::encode()` / `decode()`、本文件与测试里的手工造帧，否则两端会错位。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QtGlobal>

#include "widgets/host/WidgetProtocol.hpp"

namespace my_dock::widgets::detail
{
/**
 * @brief 信封校验的失败原因。
 *
 * @note 只用于区分日志文本；对调用方而言全部等价于 `WidgetCodec::Result::BadEnvelope`。
 */
enum class EnvelopeError : qint32
{
    None = 0,            ///< 校验通过
    UnsupportedVersion,  ///< `v` 缺失、不是数字或与 `kProtocolVersion` 不一致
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
    quint8 magicFirst{0};      ///< 首字节，必须是 `kFrameMagicFirst`（`'M'`）
    quint8 magicSecond{0};     ///< 次字节，必须是 `kFrameMagicSecond`（`'D'`）
    quint8 version{0};         ///< `ver`：必须等于 `kProtocolVersion`
    quint8 flags{0};           ///< `flags`：当前不压缩，必须为 0
    quint32 payloadLength{0};  ///< 负载长度（小端 uint32，只计 JSON 负载）
};

/**
 * @brief 帧头解析结果。
 */
enum class FrameHeaderParse : qint32
{
    TooShort = 0,  ///< 不足 `kFrameHeaderBytes` 字节，等下一次 readyRead
    Ok,            ///< 帧头合法，`header` 已写入
    BadMagic,      ///< magic 不是 `'M' 'D'`
    BadVersion,    ///< `ver` 不等于 `kProtocolVersion`
    BadFlags       ///< `flags` 非零：当前不支持压缩，已知位与未定义位都不接受
};

/**
 * @brief 给紧凑 JSON 负载加上 8 字节固定帧头。
 * @param payload UTF-8 紧凑 JSON 负载（不含帧头）。
 * @return 完整帧字节：帧头 + 负载。帧头写 `kProtocolVersion` 与 `flags = 0`。
 * @note 长度只计负载，不含帧头；本函数不检查上限，超限判定在接收侧做。
 */
QByteArray frameFromPayload(const QByteArray& payload);

/**
 * @brief 解析缓冲区头部的 8 字节帧头。
 * @param buffer 接收缓冲区。
 * @param header 帧头字段；不足 8 字节时不写，足够时**即使非法也写入**，
 *               便于调用方在日志里写清是哪个值不对。
 * @return `TooShort` 表示还要等数据；其余非 `Ok` 都对应一个必须断开的协议错误。
 */
FrameHeaderParse readFrameHeader(const QByteArray& buffer, FrameHeader* header);

/**
 * @brief 把一条消息转成信封 JSON 对象。
 * @param message 待编码消息，按 `type` 只写出该类型有效的字段。
 * @return 信封对象，可直接交给 `QJsonDocument` 序列化。
 * @note 不做字段校验：`message` 本身不合法时也照写，问题留给接收侧的信封校验暴露。
 */
QJsonObject envelopeFromMessage(const Message& message);

/**
 * @brief 校验信封 JSON 并还原成消息。
 * @param envelope 解析后的 JSON 对象。
 * @param message 校验通过时写入消息内容。
 * @return 校验通过返回 `EnvelopeError::None`；失败返回具体原因，`message` 不被修改。
 * @note `message` 允许为 nullptr（只校验不输出）。不认识的 `method` 原文照留，
 *       不认识的 `error.code` 按 `ErrorCode::Internal` 接受，两者都不算信封错误。
 */
EnvelopeError messageFromEnvelope(const QJsonObject& envelope, Message* message);

/**
 * @brief 取信封校验失败原因的可读文本。
 * @param error 失败原因。
 * @return 中文短语，只用于日志，不展示给用户。
 */
QString envelopeErrorReason(EnvelopeError error);
}  // namespace my_dock::widgets::detail
