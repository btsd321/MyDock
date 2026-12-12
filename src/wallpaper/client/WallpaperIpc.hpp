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
 * `wallpaper.textureHandles` / `wallpaper.frameTexture` / `wallpaper.error`；
 * - 认识的错误码：通用的 `unknown_method` / `invalid_params` / `internal` 加壁纸业务错误码。
 *
 * 请求参数：
 * - `wallpaper.open`：`{descriptor, spec, surface}`，成功结果
 * `{animated}`（按来源种类给出的预期值， 以 `wallpaper.firstFrame` 的 `animated` 为准）；
 * - `wallpaper.updateSpec`：`{spec, surface}`；
 * - 事件 `wallpaper.firstFrame`：`{animated, backend}`（视频的 backend 为 `video`）；
 * - 事件 `wallpaper.frameReady`：`{sequence}`（帧序号，与共享内存头一致；只起「叫醒」作用）；
 * - 事件 `wallpaper.textureHandles`：`{width, height, count, handles, generation}`（句柄已复制
 * 进 dock 进程，数值以字符串传输）；
 * - 事件 `wallpaper.frameTexture`：`{index, generation}`（环下标 + 环代号）；
 * - 事件 `wallpaper.error`：`{code, message, fatal}`。
 *
 * @note 只依赖 QtCore 与 `ipc` 的编解码参数类型；方法名与参数键只允许追加，不得改名。
 */
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>
#include <cmath>
#include <limits>

#include "ipc/FrameCodec.hpp"
#include "ipc/IpcMessage.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"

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
            wallpaperPingMethod(),
            wallpaperShutdownMethod()};
}

/**
 * @brief 宿主允许推给 dock 的事件方法名。
 * @return `wallpaper.firstFrame`、`wallpaper.frameReady`、`wallpaper.textureHandles`、
 *         `wallpaper.frameTexture` 与 `wallpaper.error`。
 */
inline QStringList wallpaperHostEventNames()
{
    return {wallpaperMethodName(WallpaperMethod::FirstFrame),
            wallpaperMethodName(WallpaperMethod::FrameReady),
            wallpaperMethodName(WallpaperMethod::TextureHandles),
            wallpaperMethodName(WallpaperMethod::FrameTexture),
            wallpaperMethodName(WallpaperMethod::Error)};
}

/**
 * @brief 把线上 JSON 数值严格解析成 `qint32`。
 * @param value JSON 值。
 * @param out 成功时写入解析出的整数。
 * @return 是整数且在 `qint32` 范围内返回 true；小数、超出范围或不是数值都返回 false。
 * @note 不能用 `QJsonValue::toInt()` 做校验：它对小数与超出范围的输入不报错，而是返回默认值 0，
 *       于是「非整数」会被当成合法的 0 放过去。
 */
inline bool wallpaperJsonInt(const QJsonValue& value, qint32* out)
{
    if (out == nullptr || !value.isDouble())
    {
        return false;
    }
    const double number = value.toDouble();
    if (!std::isfinite(number) ||
        number < static_cast<double>(std::numeric_limits<qint32>::min()) ||
        number > static_cast<double>(std::numeric_limits<qint32>::max()) ||
        std::floor(number) != number)
    {
        return false;
    }
    *out = static_cast<qint32>(number);
    return true;
}

/**
 * @brief 组装 `wallpaper.textureHandles` 的返回参数。
 * @param frameSize 环的帧像素尺寸。
 * @param handles 已复制进 dock 进程的句柄列表（数值以字符串传输，避免 JSON 精度问题）。
 * @return 参数对象。
 */
inline QJsonObject wallpaperTextureHandlesPayload(const QSize& frameSize,
                                                  const QStringList& handles)
{
    QJsonArray list;
    for (const QString& handle : handles)
    {
        list.append(handle);
    }
    QJsonObject params;
    params.insert(kParamTextureWidth, frameSize.width());
    params.insert(kParamTextureHeight, frameSize.height());
    params.insert(kParamTextureCount, static_cast<qint32>(handles.size()));
    params.insert(kParamTextureHandles, list);
    return params;
}

/**
 * @brief 解析 `wallpaper.textureHandles` 的返回参数。
 * @param params 参数对象。
 * @param frameSize 输出：帧像素尺寸。
 * @param handles 输出：句柄字符串列表。
 * @return 字段齐全且合法返回 true；缺字段、尺寸不是正整数、句柄不是字符串或列表为空都返回
 *         false。
 */
inline bool wallpaperTextureHandlesFromPayload(const QJsonObject& params, QSize* frameSize,
                                               QStringList* handles)
{
    if (frameSize == nullptr || handles == nullptr)
    {
        return false;
    }
    const QJsonValue width = params.value(kParamTextureWidth);
    const QJsonValue height = params.value(kParamTextureHeight);
    const QJsonValue list = params.value(kParamTextureHandles);
    if (!width.isDouble() || !height.isDouble() || !list.isArray())
    {
        return false;
    }
    qint32 w = 0;
    qint32 h = 0;
    if (!wallpaperJsonInt(width, &w) || !wallpaperJsonInt(height, &h) || w <= 0 || h <= 0)
    {
        return false;
    }
    QStringList parsed;
    const QJsonArray array = list.toArray();
    for (const QJsonValue& value : array)
    {
        if (!value.isString())
        {
            return false;
        }
        parsed.append(value.toString());
    }
    if (parsed.isEmpty())
    {
        return false;
    }
    *frameSize = QSize(w, h);
    *handles = parsed;
    return true;
}

/**
 * @brief 组装 `wallpaper.frameTexture` 的事件参数。
 * @param index 当前可读的环下标。
 * @param generation 环代号。
 * @return 参数对象。
 */
inline QJsonObject wallpaperFrameTexturePayload(qint32 index, qint32 generation)
{
    QJsonObject params;
    params.insert(kParamTextureIndex, index);
    params.insert(kParamTextureGeneration, generation);
    return params;
}

/**
 * @brief 解析 `wallpaper.frameTexture` 的事件参数。
 * @param params 参数对象。
 * @param index 输出：环下标。
 * @param generation 输出：环代号。
 * @return 两个字段都是非负整数返回 true；缺字段、小数、超出 `qint32` 范围或负数返回 false。
 */
inline bool wallpaperFrameTextureFromPayload(const QJsonObject& params, qint32* index,
                                             qint32* generation)
{
    if (index == nullptr || generation == nullptr)
    {
        return false;
    }
    const QJsonValue indexValue = params.value(kParamTextureIndex);
    const QJsonValue generationValue = params.value(kParamTextureGeneration);
    if (!indexValue.isDouble() || !generationValue.isDouble())
    {
        return false;
    }
    qint32 parsedIndex = 0;
    qint32 parsedGeneration = 0;
    if (!wallpaperJsonInt(indexValue, &parsedIndex) ||
        !wallpaperJsonInt(generationValue, &parsedGeneration) || parsedIndex < 0 ||
        parsedGeneration < 0)
    {
        return false;
    }
    *index = parsedIndex;
    *generation = parsedGeneration;
    return true;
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
