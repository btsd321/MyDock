/**
 * @file   WallpaperProtocol.hpp
 * @brief  dock 与壁纸辅助进程（my_dock_wallpaper.exe）之间的控制协议：方法名、参数键与编解码。
 *
 * @details
 * 传输层复用 `my_dock::ipc` 的帧格式与握手（见 docs/ipc.md），本文件只定义壁纸业务：
 * | 方法 | 方向 | 参数 | 结果 |
 * |---|---|---|---|
 * | `host.hello` | 宿主 → dock | protocol / token / hostVersion / pid / backends | — |
 * | `wallpaper.open` | dock → 宿主 | descriptor、spec、surface（共享内存名与代号） | animated |
 * | `wallpaper.updateSpec` | dock → 宿主 | spec、surface | — |
 * | `wallpaper.pause` / `wallpaper.resume` | dock → 宿主 | — | — |
 * | `wallpaper.close` | dock → 宿主 | — | — |
 * | `host.ping` / `host.shutdown` | dock → 宿主 | — | — |
 * | `wallpaper.firstFrame` | 宿主 → dock（事件） | animated、backend | — |
 * | `wallpaper.frameReady` | 宿主 → dock（事件） | sequence | — |
 * | `wallpaper.textureHandles` | 宿主 → dock（事件） | width、height、count、handles、generation |
 * — | | `wallpaper.frameTexture` | 宿主 → dock（事件） | index、generation | — | |
 * `wallpaper.error` | 宿主 → dock（事件） | code、message、fatal | — |
 *
 * 帧数据的两种通路都不走管道：像素路径每帧经 `ipc::SharedFrameBuffer` 发布；窗口呈现方式下
 * 宿主把缩放结果写进共享 NT 句柄纹理环，用 `wallpaper.textureHandles` 交付句柄、用
 * `wallpaper.frameTexture` 通知「环里又写好一帧」，管道只传控制命令。
 * 共享内存由 dock 创建并拥有，名字随 `surface` 参数下发（只在已握手的管道上出现）。
 *
 * @note
 * - 只依赖 QtCore；编解码失败返回 false 并写 error，不抛异常。
 * - 方法名与参数键是线上契约：只允许追加，不得改名。
 * - 宿主端收到的 descriptor 是不可信输入：路径必须由宿主自行校验存在性与类型，
 *   解码 / 渲染全程按边界检查处理。
 */
#pragma once

#include <QJsonObject>
#include <QString>
#include <QtGlobal>

#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaper
{
/// 壁纸协议版本：写入 `host.hello` 的 `protocol` 字段，两端不一致即断开。
inline constexpr qint32 kWallpaperProtocolVersion = 1;

/// 辅助进程可执行文件名（不含扩展名），与 dock 同目录。
inline QString wallpaperHostExecutableBaseName()
{
    return QStringLiteral("my_dock_wallpaper");
}

/// 管道名前缀：完整名由 `ipc::sessionScopedPipeName()` 追加用户名与会话号。
inline QString wallpaperHostPipePrefix()
{
    return QStringLiteral("my_dock-wallpaper");
}

/// 承载握手令牌的环境变量名。
inline QString wallpaperTokenEnvironmentVariable()
{
    return QStringLiteral("MYDOCK_WALLPAPER_TOKEN");
}

/**
 * @brief 壁纸协议方法。
 * @note 枚举值只在进程内使用，线上一律用 `wallpaperMethodName()` 的字符串。
 */
enum class WallpaperMethod : qint32
{
    Open = 0,            ///< dock → 宿主：打开壁纸并开始出帧
    UpdateSpec = 1,      ///< dock → 宿主：输出参数变化（可能伴随共享内存重建）
    Pause = 2,           ///< dock → 宿主：暂停出帧
    Resume = 3,          ///< dock → 宿主：恢复出帧
    Close = 4,           ///< dock → 宿主：关闭当前壁纸，释放解码器 / 渲染器
    FirstFrame = 5,      ///< 宿主 → dock 事件：第一帧已发布
    Error = 6,           ///< 宿主 → dock 事件：出错
    FrameReady = 7,      ///< 宿主 → dock 事件：又发布了一帧（dock 收到即取帧）
    TextureHandles = 8,  ///< 宿主 → dock 事件：交付共享纹理环（句柄 + 尺寸 + 环代号）
    FrameTexture = 9,    ///< 宿主 → dock 事件：环里又写好一帧（带环下标与环代号）
    Count = 10           ///< 哨兵：方法总数，不是线上方法（追加枚举时放在它前面即可）
};

/**
 * @brief 取方法的线上名称。
 * @param method 协议方法。
 * @return 形如 `wallpaper.open` 的字符串。
 */
inline QString wallpaperMethodName(WallpaperMethod method)
{
    switch (method)
    {
        case WallpaperMethod::Open:
            return QStringLiteral("wallpaper.open");
        case WallpaperMethod::UpdateSpec:
            return QStringLiteral("wallpaper.updateSpec");
        case WallpaperMethod::Pause:
            return QStringLiteral("wallpaper.pause");
        case WallpaperMethod::Resume:
            return QStringLiteral("wallpaper.resume");
        case WallpaperMethod::TextureHandles:
            return QStringLiteral("wallpaper.textureHandles");
        case WallpaperMethod::FrameTexture:
            return QStringLiteral("wallpaper.frameTexture");
        case WallpaperMethod::Close:
            return QStringLiteral("wallpaper.close");
        case WallpaperMethod::FirstFrame:
            return QStringLiteral("wallpaper.firstFrame");
        case WallpaperMethod::FrameReady:
            return QStringLiteral("wallpaper.frameReady");
        case WallpaperMethod::Error:
            return QStringLiteral("wallpaper.error");
        case WallpaperMethod::Count:
            break;  // 哨兵不在线上使用
    }
    // 没有 default 分支：漏写新枚举时 /W4 的 C4061 会把它变成编译错误
    return QStringLiteral("wallpaper.error");
}

/**
 * @brief 把线上方法名解析成枚举。
 * @param name 线上方法名。
 * @param method 成功时写入枚举值。
 * @return 认识返回 true。
 */
bool wallpaperMethodFromName(const QString& name, WallpaperMethod* method);

/**
 * @brief 壁纸业务错误码（`wallpaper.error` 的 `code` 与失败响应的 `error.code`）。
 */
enum class WallpaperErrorCode : qint32
{
    SourceUnavailable = 0,   ///< `source_unavailable`：文件不存在、不可读或类型不符
    DecodeFailed = 1,        ///< `decode_failed`：视频 / 纹理解码失败
    BackendUnavailable = 2,  ///< `backend_unavailable`：没有可用的渲染后端
    Unsupported = 3,         ///< `unsupported`：来源类型或场景特性不支持
    SurfaceInvalid = 4       ///< `surface_invalid`：共享内存打不开或布局不符
};

/**
 * @brief 取错误码的线上字符串。
 * @param code 错误码。
 * @return 形如 `decode_failed` 的字符串。
 */
QString wallpaperErrorCodeKey(WallpaperErrorCode code);

/**
 * @brief 共享内存帧缓冲的描述：随 `wallpaper.open` / `wallpaper.updateSpec` 下发。
 */
struct SurfaceInfo
{
    QString mappingName;    ///< 文件映射名（由 dock 生成，含随机令牌）
    quint32 generation{0};  ///< 代号：每次重建加一，宿主写帧前必须核对头部的同一字段
    QSize frameSize;        ///< 帧像素尺寸，等于 `backdropFrameSize(spec)`
};

/**
 * @brief 把描述符编码成线上 JSON。
 * @param descriptor 壁纸描述。
 * @return `{"kind":"image|video|scene", ...来源字段, "origin":..., "monitor":...}`。
 */
QJsonObject encodeDescriptor(const WallpaperDescriptor& descriptor);

/**
 * @brief 从线上 JSON 解码描述符。
 * @param object 线上 JSON。
 * @param descriptor 成功时写入。
 * @param error 失败原因，可为 nullptr。
 * @return 字段齐全、类型正确返回 true。
 * @note 只校验结构，不校验路径是否存在（那是宿主打开来源时的职责）。
 */
bool decodeDescriptor(const QJsonObject& object, WallpaperDescriptor* descriptor, QString* error);

/**
 * @brief 把播放参数编码成线上 JSON。
 * @param spec 播放参数。
 * @return 线上 JSON。
 */
QJsonObject encodePlaybackSpec(const PlaybackSpec& spec);

/**
 * @brief 从线上 JSON 解码播放参数。
 * @param object 线上 JSON。
 * @param spec 成功时写入。
 * @param error 失败原因，可为 nullptr。
 * @return 必需字段齐全且取值合法返回 true：逻辑尺寸的两条边必须是正整数（不是整数、非正或
 *         超过安全整数上限都失败，超过逻辑边上限则钳制），像素比必须是有限正数（超过上限钳制）；
 *         `blur` 与 `maxFps` 越界只钳制，字段缺失取默认值。
 */
bool decodePlaybackSpec(const QJsonObject& object, PlaybackSpec* spec, QString* error);

/**
 * @brief 把共享内存描述编码成线上 JSON。
 * @param surface 共享内存描述。
 * @return 线上 JSON。
 */
QJsonObject encodeSurfaceInfo(const SurfaceInfo& surface);

/**
 * @brief 从线上 JSON 解码共享内存描述。
 * @param object 线上 JSON。
 * @param surface 成功时写入。
 * @param error 失败原因，可为 nullptr。
 * @return 字段齐全且尺寸不超过 `kMaxBackdropFramePixels` 返回 true。
 */
bool decodeSurfaceInfo(const QJsonObject& object, SurfaceInfo* surface, QString* error);
}  // namespace my_dock::wallpaper
