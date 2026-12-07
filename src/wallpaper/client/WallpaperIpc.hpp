/**
 * @file   WallpaperIpc.hpp
 * @brief  壁纸协议在 `my_dock::ipc` 传输层上的取值：方法方向表、编解码参数、请求与事件的参数键。
 *
 * @details
 * dock 侧监督者（`WallpaperHostSupervisor`）与辅助进程侧连接（`my_dock_wallpaper.exe`）
 * 都从这里取同一份取值，两端不会各写一份：
 * - 握手 / 心跳 / 关闭方法名：`host.hello`、`host.ping`、`host.shutdown`（与 docs/ipc.md §5
 * 一致）；
 * - dock → 宿主：`wallpaper.open` / `updateSpec` / `pause` / `resume` / `close` 加心跳与关闭；
 * - 宿主 → dock：`host.hello` 与事件 `wallpaper.firstFrame` / `wallpaper.frameReady` /
 * `wallpaper.error`；
 * - 认识的错误码：通用的 `unknown_method` / `invalid_params` / `internal` 加壁纸业务错误码。
 *
 * 请求参数：
 * - `wallpaper.open`：`{descriptor, spec, surface}`，成功结果
 * `{animated}`（按来源种类给出的预期值， 以 `wallpaper.firstFrame` 的 `animated` 为准）；
 * - `wallpaper.updateSpec`：`{spec, surface}`；
 * - 事件 `wallpaper.firstFrame`：`{animated, backend}`（视频的 backend 为 `video`）；
 * - 事件 `wallpaper.frameReady`：`{sequence}`（帧序号，与共享内存头一致；只起「叫醒」作用）；
 * - 事件 `wallpaper.error`：`{code, message, fatal}`。
 *
 * @note 只依赖 QtCore 与 `ipc` 的编解码参数类型；方法名与参数键只允许追加，不得改名。
 */
#pragma once

#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include "ipc/FrameCodec.hpp"
#include "ipc/IpcMessage.hpp"
#include "wallpaper/WallpaperProtocol.hpp"

namespace my_dock::wallpaper
{
/// `wallpaper.open` 参数：壁纸描述（只有 `open` 带它，`updateSpec` 不带）。
inline constexpr QStringView kParamDescriptor = u"descriptor";
/// `wallpaper.open` / `updateSpec` 参数：播放参数。
inline constexpr QStringView kParamSpec = u"spec";
/// `wallpaper.open` / `updateSpec` 参数：共享内存描述。
inline constexpr QStringView kParamSurface = u"surface";
/// `wallpaper.open` 结果与 `wallpaper.firstFrame` 参数：是否持续出帧。
inline constexpr QStringView kParamAnimated = u"animated";
/// `wallpaper.firstFrame` 参数：出帧所用的后端（`video` / `vulkan` / `opengl`）。
inline constexpr QStringView kParamBackend = u"backend";
/// `wallpaper.error` 参数：错误码。
inline constexpr QStringView kParamCode = u"code";
/// `wallpaper.error` 参数：可读说明（只进日志）。
inline constexpr QStringView kParamMessage = u"message";
/// `wallpaper.error` 参数：是否不可恢复（dock 据此回退到下一级来源）。
inline constexpr QStringView kParamFatal = u"fatal";
/// `wallpaper.frameReady` 参数：刚发布的帧序号（与共享内存头里的序号一致）。
inline constexpr QStringView kParamSequence = u"sequence";

/// 共享纹理环的返回字段：帧尺寸、张数、句柄列表（已复制进 dock 进程）。
inline constexpr QStringView kParamTextureWidth = u"width";
inline constexpr QStringView kParamTextureHeight = u"height";
inline constexpr QStringView kParamTextureCount = u"count";
inline constexpr QStringView kParamTextureHandles = u"handles";
/// 共享纹理环事件的字段：环下标与环代号。
inline constexpr QStringView kParamTextureIndex = u"index";
inline constexpr QStringView kParamTextureGeneration = u"generation";

/// `wallpaper.firstFrame` 的 backend 取值：视频解码出帧。
inline QString videoBackendKey()
{
    return QStringLiteral("video");
}

/// 握手方法名（宿主 → dock 请求）。
inline QString wallpaperHelloMethod()
{
    return QStringLiteral("host.hello");
}

/// 心跳方法名（dock → 宿主请求）。
inline QString wallpaperPingMethod()
{
    return QStringLiteral("host.ping");
}

/// 正常关闭方法名（dock → 宿主请求）。
inline QString wallpaperShutdownMethod()
{
    return QStringLiteral("host.shutdown");
}

/**
 * @brief dock → 宿主方向全部方法的线上名称。
 * @return 五个 `wallpaper.*` 控制方法加心跳与关闭。
 */
inline QStringList wallpaperDockToHostMethodNames()
{
    return {wallpaperMethodName(WallpaperMethod::Open),
            wallpaperMethodName(WallpaperMethod::UpdateSpec),
            wallpaperMethodName(WallpaperMethod::Pause),
            wallpaperMethodName(WallpaperMethod::Resume),
            wallpaperMethodName(WallpaperMethod::Close),
            wallpaperMethodName(WallpaperMethod::TextureHandles),
            wallpaperPingMethod(),
            wallpaperShutdownMethod()};
}

/**
 * @brief 宿主允许推给 dock 的事件方法名。
 * @return `wallpaper.firstFrame`、`wallpaper.frameReady` 与 `wallpaper.error`。
 */
inline QStringList wallpaperHostEventNames()
{
    return {wallpaperMethodName(WallpaperMethod::FirstFrame),
            wallpaperMethodName(WallpaperMethod::FrameReady),
            wallpaperMethodName(WallpaperMethod::FrameTexture),
            wallpaperMethodName(WallpaperMethod::Error)};
}

/**
 * @brief 宿主 → dock 方向全部方法的线上名称（握手与事件）。
 * @return 名称列表。
 */
inline QStringList wallpaperHostToDockMethodNames()
{
    QStringList names = wallpaperHostEventNames();
    names.prepend(wallpaperHelloMethod());
    return names;
}

/**
 * @brief 认识的错误码（通用 + 壁纸业务）。
 * @return 线上字符串列表。
 */
inline QStringList wallpaperKnownErrorCodes()
{
    return {ipc::errorUnknownMethod(),
            ipc::errorInvalidParams(),
            ipc::errorInternal(),
            wallpaperErrorCodeKey(WallpaperErrorCode::SourceUnavailable),
            wallpaperErrorCodeKey(WallpaperErrorCode::DecodeFailed),
            wallpaperErrorCodeKey(WallpaperErrorCode::BackendUnavailable),
            wallpaperErrorCodeKey(WallpaperErrorCode::Unsupported),
            wallpaperErrorCodeKey(WallpaperErrorCode::SurfaceInvalid)};
}

/**
 * @brief 壁纸协议的帧编解码参数。
 * @return 协议版本 `kWallpaperProtocolVersion`、默认负载上限与认识的错误码表。
 */
inline ipc::FrameCodec::Options wallpaperCodecOptions()
{
    ipc::FrameCodec::Options options;
    options.protocolVersion = kWallpaperProtocolVersion;
    options.maxPayloadBytes = ipc::kDefaultMaxPayloadBytes;
    options.knownErrorCodes = wallpaperKnownErrorCodes();
    return options;
}

/**
 * @brief 壁纸宿主的会话管道名。
 * @return `my_dock-wallpaper-<用户名>-<会话号>`，两端各算一次得到同一字符串。
 */
QString wallpaperHostPipeName();
}  // namespace my_dock::wallpaper
