/**
 * @file   IpcMessage.hpp
 * @brief  进程间通信的消息结构与通用错误码。
 *
 * @details
 * dock 与各辅助进程（小部件宿主、壁纸宿主）共用同一种信封：请求、响应、事件三类消息，
 * 字段含义见 docs/ipc.md。`method` 与 `error.code` 都保存线上原文：具体业务的方法表与
 * 业务错误码由各自模块定义，并负责与字符串互相转换；通用库只定义三个线上通用错误码
 * 与四条只出现在 `requestFailed()` 里的本地失败原因。
 *
 * @note 只依赖 QtCore，可无 GUI 单测。
 */

#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QtGlobal>

namespace my_dock::ipc
{
/// 握手超时（毫秒）：子进程连上后这么久还没完成握手就按失败处理（父子两端共用）。
/// 取 15 秒是为冷启动留余量：辅助进程要加载 Qt + FFmpeg 等几十 MB 的 DLL，本机实测冷启动
/// 2.8 秒（安全软件扫描 / 机械盘 / 首次加载还会更慢）；原来的 3 秒会把正常冷启动误判成
/// 握手超时，结束子进程再重启，启动台于是有几秒钟完全没有背景。
inline constexpr qint32 kDefaultHandshakeTimeoutMs = 15000;

/**
 * @brief 消息类型：信封的 `type` 字段。
 */
enum class MessageType : qint32
{
    Request = 0,   ///< 请求，带发送方自增 id
    Response = 1,  ///< 响应，原样带回请求的 id
    Event = 2      ///< 事件，没有 id
};

/**
 * @brief 通用错误码：不认识的方法名。
 * @return 线上取值 `unknown_method`。
 */
inline QString errorUnknownMethod()
{
    return QStringLiteral("unknown_method");
}

/**
 * @brief 通用错误码：参数缺失或类型错误。
 * @return 线上取值 `invalid_params`。
 */
inline QString errorInvalidParams()
{
    return QStringLiteral("invalid_params");
}

/**
 * @brief 通用错误码：对端内部错误。
 * @return 线上取值 `internal`。
 */
inline QString errorInternal()
{
    return QStringLiteral("internal");
}

/**
 * @brief 本地失败原因：通道未握手，请求没有发出。
 * @return `requestFailed()` 里的错误码 `not_ready`（不上线）。
 */
inline QString errorNotReady()
{
    return QStringLiteral("not_ready");
}

/**
 * @brief 本地失败原因：写管道失败。
 * @return `requestFailed()` 里的错误码 `io`（不上线）。
 */
inline QString errorIo()
{
    return QStringLiteral("io");
}

/**
 * @brief 本地失败原因：请求在 `requestTimeoutMs` 内没有响应。
 * @return `requestFailed()` 里的错误码 `timeout`（不上线）。
 */
inline QString errorTimeout()
{
    return QStringLiteral("timeout");
}

/**
 * @brief 本地失败原因：连接断开时请求仍在途。
 * @return `requestFailed()` 里的错误码 `disconnected`（不上线）。
 */
inline QString errorDisconnected()
{
    return QStringLiteral("disconnected");
}

/**
 * @brief 一条解出 / 待编码的协议消息。
 *
 * @details
 * 请求、响应、事件共用一个结构，用 `type` 区分哪些字段有效：
 * - 请求：`id`、`method`、`params` 有效；
 * - 响应：`id`、`ok`、`result`（成功）或 `errorCode` / `errorMessage`（失败）有效；
 * - 事件：`method`、`params` 有效，`id` 恒为 0。
 *
 * @note `method` 与 `errorCode` 保存线上原文：解析失败时仍能回 `unknown_method`，
 *       业务层需要枚举时用自己的解析函数转换。
 */
struct Message
{
    MessageType type{MessageType::Request};  ///< 消息类型
    qint32 id{0};                            ///< 请求 id（正自增）；响应原样带回；事件为 0
    QString method;                          ///< 请求 / 事件的方法名（线上原文）
    QJsonObject params;                      ///< 请求 / 事件的参数
    bool ok{false};                          ///< 仅响应有效
    QJsonValue result;                       ///< 仅成功响应的结果
    QString errorCode{errorInternal()};      ///< 仅失败响应的错误码（线上原文）
    QString errorMessage;                    ///< 仅失败响应的可读说明（只用于日志，不展示给用户）
};
}  // namespace my_dock::ipc
