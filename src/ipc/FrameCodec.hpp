/**
 * @file   FrameCodec.hpp
 * @brief  进程间通信的帧编解码器：8 字节帧头 + 紧凑 JSON 信封。
 *
 * @details
 * 帧格式为「8 字节固定头 + UTF-8 紧凑 JSON 负载」：
 * magic `MD`(2) + 协议版本(1) + flags(1) + 负载长度小端 uint32(4)，长度只计负载、
 * 不含帧头。协议版本与负载上限由调用方通过 `Options` 提供：帧头的 `ver` 字节与信封的
 * `v` 字段都取同一个版本号，两处不一致即不兼容。完整契约见 docs/ipc.md。
 *
 * 解码遵循三条约定：
 * - 数据不足（帧头或负载不完整）返回 `NeedMoreData`，**不修改**缓冲区与输出消息；
 * - 帧头不合法返回 `BadHeader`，超限、坏 JSON、坏信封分别返回 `FrameTooLarge` /
 *   `BadJson` / `BadEnvelope`；编解码器只报告原因，不断开连接；
 * - 解码成功才消费缓冲区：粘包时一次只解一帧，剩余字节留给下一次调用。
 *
 * @note
 * - 只依赖 QtCore，可无 GUI 单测；全部方法无副作用状态，可在任意线程调用（缓冲区由调用方独占）。
 * - `NeedMoreData` 是正常结果：缓冲区与输出消息都不变，调用方等下一次 `readyRead` 再解；
 *   其余非 `Ok` 结果才必须断开连接——粘在缓冲区里的半帧没有意义，不做 magic 重同步。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include "ipc/IpcMessage.hpp"

namespace my_dock::ipc
{
/// 帧头 magic 首字节（`'M'`）：用于一眼识别「这是不是我们的帧」，并让错位立刻暴露。
inline constexpr quint8 kFrameMagicFirst = 0x4DU;

/// 帧头 magic 次字节（`'D'`）。
inline constexpr quint8 kFrameMagicSecond = 0x44U;

/// 帧头长度（字节）：magic(2) + ver(1) + flags(1) + payloadLen 小端(4)。
inline constexpr qsizetype kFrameHeaderBytes = 8;

/// 帧头 `flags` 的已定义位：bit0 = 负载用 zlib 压缩。当前不压缩，发送方必须写 0。
inline constexpr quint8 kFrameFlagCompressed = 0x01U;

/// 帧头 `flags` 允许的全部位；出现任何未定义位都按协议错误断开。
inline constexpr quint8 kFrameFlagKnownMask = kFrameFlagCompressed;

/// 默认的单帧**负载**上限（字节）：不含 8 字节帧头。
inline constexpr qsizetype kDefaultMaxPayloadBytes = 1024 * 1024;

/**
 * @brief 帧编解码器：把 `Message` 与字节流互相转换。
 *
 * @note 只处理单帧，不做连接管理、握手顺序与超时判定，那些属于通道与监督者。
 */
class FrameCodec final
{
public:
    /**
     * @brief 编解码参数。
     */
    struct Options
    {
        qint32 protocolVersion{1};                           ///< 帧头 `ver` 与信封 `v` 的取值
        qsizetype maxPayloadBytes{kDefaultMaxPayloadBytes};  ///< 单帧负载上限
        /// 认识的错误码；非空时不在表里的 `error.code` 按 `internal` 接受。空表示原文照留。
        QStringList knownErrorCodes;
    };

    /**
     * @brief 解码结果。
     */
    enum class Result : qint32
    {
        Ok = 0,             ///< 解出一帧，`buffer` 已消费该帧
        NeedMoreData = 1,   ///< 数据不足，`buffer` 保持不变，等下一次 readyRead
        BadHeader = 2,      ///< magic、版本或 flags 不合法（含未定义标志位），必须断开
        FrameTooLarge = 3,  ///< 长度字段超过负载上限，调用方必须断开
        BadJson = 4,        ///< JSON 解析失败，调用方必须断开
        BadEnvelope = 5     ///< 信封字段缺失或类型错误，调用方必须断开
    };

    /**
     * @brief 用给定参数构造编解码器。
     * @param options 编解码参数，按值保存。
     */
    explicit FrameCodec(const Options& options);

    /// @brief 当前参数。
    const Options& options() const;

    /**
     * @brief 编码一条消息。
     * @param message 待编码消息，按 `type` 只写出该类型有效的字段。
     * @return 完整帧字节（8 字节帧头 + JSON 负载）。
     * @note 不检查大小与字段合法性：超限与信封错误留给接收侧判定。
     */
    QByteArray encode(const Message& message) const;

    /**
     * @brief 从缓冲区头部解码一帧。
     * @param buffer 接收缓冲区；成功时从头部消费掉该帧。
     * @param message 解码成功时写入消息内容，允许为 nullptr。
     * @return 解码结果；除 `Ok` 外 `buffer` 与 `message` 都不被修改。
     * @note 长度字段为 0 或信封不合法时返回 `BadEnvelope`，不返回 `Ok`。
     */
    Result decode(QByteArray& buffer, Message* message) const;

    /**
     * @brief 构造一条请求消息。
     * @param method 线上方法名。
     * @param id 发送方自增 id（正整数）。
     * @param params 参数对象，缺省为空。
     * @return 可直接交给 `encode()` 的消息。
     */
    static Message request(const QString& method, qint32 id, const QJsonObject& params = {});

    /**
     * @brief 构造一条成功响应。
     * @param id 对应请求的 id。
     * @param result 结果值，缺省为 null。
     * @return 可直接交给 `encode()` 的消息。
     */
    static Message response(qint32 id, const QJsonValue& result = QJsonValue());

    /**
     * @brief 构造一条失败响应。
     * @param id 对应请求的 id。
     * @param code 线上错误码。
     * @param errorMessage 可读说明（只进日志）。
     * @return 可直接交给 `encode()` 的消息。
     */
    static Message errorResponse(qint32 id, const QString& code, QStringView errorMessage);

    /**
     * @brief 构造一条事件消息。
     * @param method 线上方法名。
     * @param params 事件参数，缺省为空。
     * @return 可直接交给 `encode()` 的消息。
     */
    static Message event(const QString& method, const QJsonObject& params = {});

private:
    Options m_options;  ///< 编解码参数
};
}  // namespace my_dock::ipc
