/**
 * @file   WidgetProtocol.hpp
 * @brief  小部件宿主 IPC 协议：版本、方法名、错误码、消息结构与编解码器接口。
 *
 * @details
 * dock（`my_dock.exe`）与小部件宿主（`my_dock_widgets.exe`）经 `QLocalSocket`
 * （Windows 上即命名管道）通信，帧格式为「8 字节固定头 + UTF-8 紧凑 JSON 负载」：
 * magic `MD`(2) + 协议版本(1) + flags(1) + 负载长度小端 uint32(4)。
 * 本文件只放协议常量、方法枚举、错误码、消息结构与 `WidgetCodec` 的接口声明，
 * 实现见 `WidgetCodec.cpp`。契约全文见 [docs/widget-host.md]
 * §2、§3、§4，两边必须同步修改。
 *
 * @note
 * - 本文件只依赖 QtCore：协议层不感知窗口、皮肤与 Win32，可直接无 GUI 单测。
 * - 字符串常量一律经 inline 函数返回 `QStringLiteral`，不定义命名空间级 `QString`
 *   常量（静态初始化顺序问题，见 [docs/cpp-typle.md] 第三章）。
 * - 单帧上限 `kMaxFrameBytes`；超限、JSON 损坏或信封不合法时**调用方必须断开连接**，
 *   由监督者按崩溃处理（[docs/widget-host.md] §3）。编解码器只报告原因，不做断开。
 * - `v` 不一致时不兼容旧版本：dock 记日志并结束宿主（[docs/widget-host.md] §3）。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringView>
#include <QtGlobal>

namespace my_dock::widgets
{
/// 协议版本：帧头的 `ver` 字节与信封的 `v` 字段都取这个值，两处不一致即不兼容。
inline constexpr qint32 kProtocolVersion = 1;

/// 插件 API 版本：写入 `host.hello` 参数，也是 `widget.json` 里 `engines.mydock` 的比对基准。
inline constexpr qint32 kWidgetApiVersion = 1;

/// 帧头 magic 首字节（`'M'`）：用于一眼识别「这是不是我们的帧」，并让错位立刻暴露。
inline constexpr quint8 kFrameMagicFirst = 0x4DU;

/// 帧头 magic 次字节（`'D'`）。
inline constexpr quint8 kFrameMagicSecond = 0x44U;

/// 单帧**负载**上限（字节）：不含 8 字节帧头。超限即断开（契约 §3）。
inline constexpr qsizetype kMaxFrameBytes = 1024 * 1024;

/// 帧头长度（字节）：magic(2) + ver(1) + flags(1) + payloadLen 小端(4)。
inline constexpr qsizetype kFrameHeaderBytes = 8;

/// 帧头 `flags` 的已定义位：bit0 = 负载用 zlib 压缩。当前不压缩，发送方必须写 0。
inline constexpr quint8 kFrameFlagCompressed = 0x01U;

/// 帧头 `flags` 允许的全部位；出现任何未定义位都按协议错误断开。
inline constexpr quint8 kFrameFlagKnownMask = kFrameFlagCompressed;

/// 心跳间隔（毫秒）：dock 每 5 秒发一次 `host.ping`。
inline constexpr qint32 kPingIntervalMs = 5000;

/// 心跳响应超时（毫秒）：超时未收到响应记一次超时。
inline constexpr qint32 kPingTimeoutMs = 3000;

/// 连续心跳超时次数：达到即结束宿主并计入崩溃次数。
inline constexpr qint32 kMaxPingTimeouts = 3;

/// 承载令牌的环境变量名：每次拉起宿主前由 dock 生成 128 位随机令牌写入。
inline QString tokenEnvironmentVariable()
{
    return QStringLiteral("MYDOCK_WIDGET_TOKEN");
}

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
 * @brief 协议方法：信封的 `method` 字段。
 *
 * @note 枚举值只在进程内使用，落盘与传输一律用 `methodName()` 的字符串，
 *       因此增加方法时不需要考虑数值稳定性。
 */
enum class WidgetMethod : qint32
{
    HostHello = 0,           ///< 宿主 → dock：握手（必须是宿主连上后的第一帧）
    WidgetList = 1,          ///< dock → 宿主：查询全部实例
    WidgetAdd = 2,           ///< dock → 宿主：新增实例
    WidgetRemove = 3,        ///< dock → 宿主：删除实例及其数据文件
    WidgetSetVisible = 4,    ///< dock → 宿主：显示 / 隐藏（`*` 表示全部）
    WidgetConfigure = 5,     ///< dock → 宿主：合并修改实例设置
    HostSetSkin = 6,         ///< dock → 宿主：切换皮肤
    HostPing = 7,            ///< dock → 宿主：心跳
    HostShutdown = 8,        ///< dock → 宿主：正常退出
    WidgetChanged = 9,       ///< 宿主 → dock：推送全量实例列表
    WidgetQuarantined = 10,  ///< 宿主 → dock：实例被隔离
    HostError = 11           ///< 宿主 → dock：非致命错误
};

/**
 * @brief 协议错误码：失败响应的 `error.code`。
 */
enum class ErrorCode : qint32
{
    UnknownMethod = 0,    ///< `unknown_method`：不认识的方法名
    UnknownType = 1,      ///< `unknown_type`：不认识的小部件类型
    UnknownInstance = 2,  ///< `unknown_instance`：实例 id 不存在
    InvalidParams = 3,    ///< `invalid_params`：参数缺失或类型错误
    Internal = 4,         ///< `internal`：宿主内部错误
    AlreadyExists = 5     ///< `already_exists`：单实例类型已存在
};

/**
 * @brief 取方法的线上名称。
 * @param method 协议方法。
 * @return 形如 `widget.add` 的字符串。
 */
inline QString methodName(WidgetMethod method)
{
    switch (method)
    {
        case WidgetMethod::HostHello:
            return QStringLiteral("host.hello");
        case WidgetMethod::WidgetList:
            return QStringLiteral("widget.list");
        case WidgetMethod::WidgetAdd:
            return QStringLiteral("widget.add");
        case WidgetMethod::WidgetRemove:
            return QStringLiteral("widget.remove");
        case WidgetMethod::WidgetSetVisible:
            return QStringLiteral("widget.setVisible");
        case WidgetMethod::WidgetConfigure:
            return QStringLiteral("widget.configure");
        case WidgetMethod::HostSetSkin:
            return QStringLiteral("host.setSkin");
        case WidgetMethod::HostPing:
            return QStringLiteral("host.ping");
        case WidgetMethod::HostShutdown:
            return QStringLiteral("host.shutdown");
        case WidgetMethod::WidgetChanged:
            return QStringLiteral("widget.changed");
        case WidgetMethod::WidgetQuarantined:
            return QStringLiteral("widget.quarantined");
        case WidgetMethod::HostError:
            return QStringLiteral("host.error");
    }
    return QString();
}

/**
 * @brief 全部协议方法，顺序即枚举声明顺序。
 * @return 12 个方法的列表。
 * @note 解析与测试都遍历这张表：新增方法只改枚举、`methodName()` 与这里，
 *       不会出现「枚举加了但解析表漏了」的线上不兼容。
 */
inline QList<WidgetMethod> allWidgetMethods()
{
    return {
        WidgetMethod::HostHello,     WidgetMethod::WidgetList,        WidgetMethod::WidgetAdd,
        WidgetMethod::WidgetRemove,  WidgetMethod::WidgetSetVisible,  WidgetMethod::WidgetConfigure,
        WidgetMethod::HostSetSkin,   WidgetMethod::HostPing,          WidgetMethod::HostShutdown,
        WidgetMethod::WidgetChanged, WidgetMethod::WidgetQuarantined, WidgetMethod::HostError};
}

/**
 * @brief 解析方法的线上名称。
 * @param text 信封里的 `method` 原文。
 * @param method 解析成功时写入方法枚举。
 * @return 认识该方法返回 true；否则返回 false，调用方回 `unknown_method`。
 * @note 协议层保留原文而不丢弃：不认识的方法要能回错误码，而不是静默断开。
 */
inline bool parseMethod(QStringView text, WidgetMethod* method)
{
    for (const WidgetMethod candidate : allWidgetMethods())
    {
        if (methodName(candidate) == text)
        {
            if (method != nullptr)
            {
                *method = candidate;
            }
            return true;
        }
    }
    return false;
}

/**
 * @brief 判断方法的方向是否合法。
 * @param method 协议方法。
 * @return dock → 宿主的方法返回 true，宿主 → dock 的方法返回 false。
 * @note 握手完成前收到其他帧、或收到反方向的请求，都按协议错误断开
 *       （[docs/widget-host.md] §3）。
 */
inline bool isDockToHost(WidgetMethod method)
{
    return method == WidgetMethod::WidgetList || method == WidgetMethod::WidgetAdd ||
           method == WidgetMethod::WidgetRemove || method == WidgetMethod::WidgetSetVisible ||
           method == WidgetMethod::WidgetConfigure || method == WidgetMethod::HostSetSkin ||
           method == WidgetMethod::HostPing || method == WidgetMethod::HostShutdown;
}

/**
 * @brief 取错误码的线上名称。
 * @param code 错误码。
 * @return 形如 `unknown_type` 的字符串。
 */
inline QString errorCodeName(ErrorCode code)
{
    switch (code)
    {
        case ErrorCode::UnknownMethod:
            return QStringLiteral("unknown_method");
        case ErrorCode::UnknownType:
            return QStringLiteral("unknown_type");
        case ErrorCode::UnknownInstance:
            return QStringLiteral("unknown_instance");
        case ErrorCode::InvalidParams:
            return QStringLiteral("invalid_params");
        case ErrorCode::Internal:
            return QStringLiteral("internal");
        case ErrorCode::AlreadyExists:
            return QStringLiteral("already_exists");
    }
    return QString();
}

/**
 * @brief 解析错误码名称。
 * @param text 响应里的 `error.code` 原文。
 * @param code 解析成功时写入错误码。
 * @return 认识该错误码返回 true；否则返回 false。
 * @note 不认识的错误码按 `Internal` 处理，由调用方记录日志，不因此断开连接。
 */
inline bool parseErrorCode(QStringView text, ErrorCode* code)
{
    for (const ErrorCode candidate :
         {ErrorCode::UnknownMethod, ErrorCode::UnknownType, ErrorCode::UnknownInstance,
          ErrorCode::InvalidParams, ErrorCode::Internal, ErrorCode::AlreadyExists})
    {
        if (errorCodeName(candidate) == text)
        {
            if (code != nullptr)
            {
                *code = candidate;
            }
            return true;
        }
    }
    return false;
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
 * @note `method` 保存线上原文而非枚举：解析失败时仍能回 `unknown_method`，
 *       需要枚举时用 `parseMethod()` 转换。
 */
struct Message
{
    MessageType type{MessageType::Request};    ///< 消息类型
    qint32 id{0};                              ///< 请求 id（正自增）；响应原样带回；事件为 0
    QString method;                            ///< 请求 / 事件的方法名（线上原文）
    QJsonObject params;                        ///< 请求 / 事件的参数
    bool ok{false};                            ///< 仅响应有效
    QJsonValue result;                         ///< 仅成功响应的结果
    ErrorCode errorCode{ErrorCode::Internal};  ///< 仅失败响应的错误码
    QString errorMessage;                      ///< 仅失败响应的可读说明（只用于日志，不展示给用户）
};

/**
 * @brief 帧编解码器：把 `Message` 与字节流互相转换。
 *
 * @details
 * 编码：8 字节固定头 + 紧凑 JSON；
 * 解码：从缓冲区头部解一帧，成功后把该帧字节从缓冲区消费掉。
 *
 * @note
 * 只处理单帧，不做连接管理、握手顺序与超时判定——那些属于监督者与宿主的职责。
 * 所有函数都是静态的、无状态的，可在任意线程调用（缓冲区由调用方独占）。
 */
class WidgetCodec
{
public:
    /**
     * @brief 解码结果。
     */
    enum class Result : qint32
    {
        Ok = 0,             ///< 解出一帧，`buffer` 已消费该帧
        NeedMoreData = 1,   ///< 数据不足，`buffer` 保持不变，等下一次 readyRead
        BadHeader = 2,      ///< magic、版本或 flags 不合法（含未定义标志位），必须断开
        FrameTooLarge = 3,  ///< 长度字段超过 `kMaxFrameBytes`（负载上限），调用方必须断开
        BadJson = 4,        ///< JSON 解析失败，调用方必须断开
        BadEnvelope = 5     ///< 信封字段缺失或类型错误，调用方必须断开
    };

    /**
     * @brief 编码一条消息。
     * @param message 待编码消息。
     * @return 完整帧字节（8 字节帧头 + JSON 负载）。
     * @note 不检查大小：内部消息都是小消息，超限判定在接收侧做。
     */
    static QByteArray encode(const Message& message);

    /**
     * @brief 从缓冲区头部解码一帧。
     * @param buffer 接收缓冲区；成功时从头部消费掉该帧。
     * @param message 解码成功时写入消息内容。
     * @return 解码结果；除 `Ok` 外 `message` 不被修改。
     * @note 需要处理半包（帧头或负载不完整）与粘包（缓冲区里有多帧）。
     *       长度字段为 0 或信封不合法时返回 `BadEnvelope`，不返回 `Ok`。
     */
    static Result decode(QByteArray& buffer, Message* message);

    /**
     * @brief 构造一条请求消息。
     * @param method 协议方法。
     * @param id 发送方自增 id（正整数）。
     * @param params 参数对象，缺省为空。
     * @return 可直接交给 `encode()` 的消息。
     */
    static Message request(WidgetMethod method, qint32 id, const QJsonObject& params = {});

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
     * @param code 错误码。
     * @param errorMessage 可读说明（只进日志）。
     * @return 可直接交给 `encode()` 的消息。
     */
    static Message errorResponse(qint32 id, ErrorCode code, QStringView errorMessage);

    /**
     * @brief 构造一条事件消息。
     * @param method 协议方法（必须是宿主 → dock 方向）。
     * @param params 事件参数，缺省为空。
     * @return 可直接交给 `encode()` 的消息。
     */
    static Message event(WidgetMethod method, const QJsonObject& params = {});
};
}  // namespace my_dock::widgets
