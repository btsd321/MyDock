/**
 * @file   WidgetProtocol.hpp
 * @brief  小部件宿主的业务协议：版本、方法表、业务错误码、管道与令牌约定。
 *
 * @details
 * dock（`my_dock.exe`）与小部件宿主（`my_dock_widgets.exe`）之间的帧格式、信封、握手、
 * 心跳与重启策略都由公共库 `src/ipc` 实现（契约见 [docs/ipc.md]）。本文件只放小部件
 * 专属的部分（契约见 [docs/widget-host.md]）：
 * - 协议版本、插件 API 版本与单帧负载上限；
 * - 方法枚举 `WidgetMethod` 与线上方法名的双向映射、方向判定；
 * - 错误码枚举 `ErrorCode`：通用部分（`unknown_method` / `invalid_params` / `internal`）
 *   与 `ipc::IpcMessage.hpp` 的线上取值一致，业务部分（`unknown_type` /
 *   `unknown_instance` / `already_exists`）只在这里定义；
 * - 管道名前缀与令牌环境变量名；
 * - 交给 `ipc::FrameCodec` 的编解码参数。
 *
 * @note
 * - 本文件只依赖 QtCore：协议层不感知窗口、皮肤与 Win32，可直接无 GUI 单测。
 * - 字符串常量一律经 inline 函数返回 `QStringLiteral`，不定义命名空间级 `QString`
 *   常量（静态初始化顺序问题，见 [docs/cpp-typle.md] 第三章）。
 * - 方法名与错误码字符串是线上协议，改名即与已发布的宿主不兼容。
 */

#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include "ipc/FrameCodec.hpp"
#include "ipc/IpcMessage.hpp"

namespace my_dock::widgets
{
/// 协议版本：帧头的 `ver` 字节与信封的 `v` 字段都取这个值，两处不一致即不兼容。
inline constexpr qint32 kProtocolVersion = 1;

/// 插件 API 版本：写入 `host.hello` 参数，也是 `widget.json` 里 `engines.mydock` 的比对基准。
inline constexpr qint32 kWidgetApiVersion = 1;

/// 单帧**负载**上限（字节）：不含 8 字节帧头。超限即断开。
inline constexpr qsizetype kMaxFrameBytes = ipc::kDefaultMaxPayloadBytes;

/// 心跳间隔（毫秒）：dock 每 5 秒发一次 `host.ping`。
inline constexpr qint32 kPingIntervalMs = 5000;

/// 心跳响应超时（毫秒）：超时未收到响应记一次超时。
inline constexpr qint32 kPingTimeoutMs = 3000;

/// 连续心跳超时次数：达到即结束宿主并计入崩溃次数。
inline constexpr qint32 kMaxPingTimeouts = 3;

/// 握手超时（毫秒）：宿主连上后这么久还没完成 `host.hello` 就按失败处理（两端共用）。
inline constexpr qint32 kHostHandshakeTimeoutMs = ipc::kDefaultHandshakeTimeoutMs;

/// 承载令牌的环境变量名：每次拉起宿主前由 dock 生成 128 位随机令牌写入。
inline QString tokenEnvironmentVariable()
{
    return QStringLiteral("MYDOCK_WIDGET_TOKEN");
}

/// 管道名前缀：完整名为 `my_dock-widgets-<用户名>-<会话号>`（见 `ipc::sessionScopedPipeName()`）。
inline QString widgetHostPipePrefix()
{
    return QStringLiteral("my_dock-widgets");
}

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
    UnknownMethod = 0,    ///< `unknown_method`：不认识的方法名（通用）
    UnknownType = 1,      ///< `unknown_type`：不认识的小部件类型
    UnknownInstance = 2,  ///< `unknown_instance`：实例 id 不存在
    InvalidParams = 3,    ///< `invalid_params`：参数缺失或类型错误（通用）
    Internal = 4,         ///< `internal`：宿主内部错误（通用）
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
 * @note 握手完成前收到其他帧、或收到反方向的请求，都按协议错误断开。
 */
inline bool isDockToHost(WidgetMethod method)
{
    return method == WidgetMethod::WidgetList || method == WidgetMethod::WidgetAdd ||
           method == WidgetMethod::WidgetRemove || method == WidgetMethod::WidgetSetVisible ||
           method == WidgetMethod::WidgetConfigure || method == WidgetMethod::HostSetSkin ||
           method == WidgetMethod::HostPing || method == WidgetMethod::HostShutdown;
}

/**
 * @brief dock → 宿主方向全部方法的线上名称。
 * @return 名称列表，供 `ipc` 通道与连接做方向校验。
 */
inline QStringList dockToHostMethodNames()
{
    QStringList names;
    for (const WidgetMethod method : allWidgetMethods())
    {
        if (isDockToHost(method))
        {
            names.append(methodName(method));
        }
    }
    return names;
}

/**
 * @brief 宿主 → dock 方向全部方法的线上名称（握手与事件）。
 * @return 名称列表。
 */
inline QStringList hostToDockMethodNames()
{
    QStringList names;
    for (const WidgetMethod method : allWidgetMethods())
    {
        if (!isDockToHost(method))
        {
            names.append(methodName(method));
        }
    }
    return names;
}

/**
 * @brief 宿主允许推给 dock 的事件方法名。
 * @return `widget.changed` / `widget.quarantined` / `host.error`。
 */
inline QStringList hostEventNames()
{
    return {methodName(WidgetMethod::WidgetChanged), methodName(WidgetMethod::WidgetQuarantined),
            methodName(WidgetMethod::HostError)};
}

/**
 * @brief 取错误码的线上名称。
 * @param code 错误码。
 * @return 形如 `unknown_type` 的字符串；通用错误码与 `ipc` 的取值相同。
 */
inline QString errorCodeName(ErrorCode code)
{
    switch (code)
    {
        case ErrorCode::UnknownMethod:
            return ipc::errorUnknownMethod();
        case ErrorCode::UnknownType:
            return QStringLiteral("unknown_type");
        case ErrorCode::UnknownInstance:
            return QStringLiteral("unknown_instance");
        case ErrorCode::InvalidParams:
            return ipc::errorInvalidParams();
        case ErrorCode::Internal:
            return ipc::errorInternal();
        case ErrorCode::AlreadyExists:
            return QStringLiteral("already_exists");
    }
    return QString();
}

/**
 * @brief 全部错误码，顺序即枚举声明顺序。
 * @return 6 个错误码的列表。
 */
inline QList<ErrorCode> allErrorCodes()
{
    return {ErrorCode::UnknownMethod, ErrorCode::UnknownType, ErrorCode::UnknownInstance,
            ErrorCode::InvalidParams, ErrorCode::Internal,    ErrorCode::AlreadyExists};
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
    for (const ErrorCode candidate : allErrorCodes())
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
 * @brief 全部错误码的线上名称。
 * @return 名称列表；解码时不在表里的 `error.code` 按 `internal` 接受。
 */
inline QStringList knownErrorCodeNames()
{
    QStringList names;
    for (const ErrorCode code : allErrorCodes())
    {
        names.append(errorCodeName(code));
    }
    return names;
}

/**
 * @brief 小部件协议交给 `ipc::FrameCodec` 的编解码参数。
 * @return 协议版本 `kProtocolVersion`、负载上限 `kMaxFrameBytes`、认识的错误码表。
 */
inline ipc::FrameCodec::Options widgetCodecOptions()
{
    ipc::FrameCodec::Options options;
    options.protocolVersion = kProtocolVersion;
    options.maxPayloadBytes = kMaxFrameBytes;
    options.knownErrorCodes = knownErrorCodeNames();
    return options;
}
}  // namespace my_dock::widgets
