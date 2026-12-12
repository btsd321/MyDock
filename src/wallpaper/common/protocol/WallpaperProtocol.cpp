/**
 * @file   WallpaperProtocol.cpp
 * @brief  壁纸控制协议的方法名解析、错误码字符串与描述符 / 播放参数 / 共享内存描述的编解码。
 *
 * @details
 * 线上字段：
 * - 描述符：`kind`（image / video / scene）、`path`（image / video）、
 *   `projectDir` / `pkgPath` / `weAssetsDir`（scene）、`origin`（custom / wallpaper_engine /
 *   system）、`monitor`；
 * - 播放参数：`width` / `height`（逻辑尺寸）、`dpr`、`blur`、`maxFps`、
 *   `displayRefreshHz`（显示器刷新率，可选性能提示）、`presentMode`（`pixels` / `window`）、
 *   `backend`、
 *   `audio`（是否播放壁纸音轨）、`volume`（音轨音量 0–100）；
 * - 共享内存：`mapping`、`generation`、`width` / `height`（帧像素尺寸）。
 *
 * 解码规则：
 * - 字段类型不符、必需字段缺失、字符串超长、整数字段带小数，一律返回 false；
 * - 例外：`displayRefreshHz` 只是性能提示，类型不符 / 非法 / 超范围都按「未知」处理，
 *   不让整条 updateSpec 失败；
 * - `presentMode`：缺省按 `pixels`，未知字符串也按 `pixels`（前向兼容），但类型不符算错误；
 * - 播放参数里有明确取值范围的数值（`blur`、`maxFps`、`volume`、`dpr` 上限、逻辑边长上限）
 *   按契约钳制；`audio` 缺失按 false 处理；逻辑尺寸与像素比不是正数时没有可钳制的合理值，
 *   返回 false；
 * - 共享内存描述不钳制：尺寸、代号越界都返回 false（错一个字节就会写坏共享内存）；
 * - 未知键忽略：协议只追加字段，旧版本宿主要能读新版本 dock 发来的参数。
 *
 * @note 只依赖 QtCore；描述符里的路径只做结构校验，存在性与类型由宿主打开来源时检查。
 */
#include <QJsonObject>
#include <QJsonValue>
#include <QSize>
#include <QStringView>
#include <cmath>
#include <limits>
#include <type_traits>
#include <variant>

#include "wallpaper/common/protocol/WallpaperProtocol.hpp"

namespace my_dock::wallpaper
{
namespace
{
/// 线上路径的最大字符数：Windows 长路径上限。
constexpr qint32 kMaxWirePathChars = 32767;

/// 显示器键的最大字符数（`Monitor` + 若干位数字，远小于此值）。
constexpr qint32 kMaxMonitorKeyChars = 64;

/// 文件映射名的最大字符数：Win32 内核对象名上限（MAX_PATH）。
constexpr qint32 kMaxMappingNameChars = 260;

/// 逻辑尺寸单边的上限：超出钳制（帧像素总数另由 `backdropFrameSize()` 把关）。
constexpr qint32 kMaxLogicalEdge = 65535;

/// 像素比上限：超出钳制。
constexpr qreal kMaxDevicePixelRatio = 16.0;

/// JSON 数值（double）能精确表示的最大整数 2^53，整数字段的绝对上界。
constexpr qint64 kMaxSafeJsonInteger = qint64{1} << 53;

// 线上键名：只允许追加，不得改名
constexpr QStringView kKeyKind = u"kind";
constexpr QStringView kKeyPath = u"path";
constexpr QStringView kKeyProjectDir = u"projectDir";
constexpr QStringView kKeyPkgPath = u"pkgPath";
constexpr QStringView kKeyWeAssetsDir = u"weAssetsDir";
constexpr QStringView kKeyOrigin = u"origin";
constexpr QStringView kKeyMonitor = u"monitor";
constexpr QStringView kKeyWidth = u"width";
constexpr QStringView kKeyHeight = u"height";
constexpr QStringView kKeyDevicePixelRatio = u"dpr";
constexpr QStringView kKeyBlur = u"blur";
constexpr QStringView kKeyMaxFps = u"maxFps";
/// 显示器刷新率（Hz）；0 表示未知。让宿主能把发布节拍排成刷新周期的整数倍。
constexpr QStringView kKeyDisplayRefreshHz = u"displayRefreshHz";
constexpr QStringView kKeyPresentMode = u"presentMode";
constexpr QStringView kKeyBackend = u"backend";
constexpr QStringView kKeyAudioEnabled = u"audio";
constexpr QStringView kKeyAudioVolume = u"volume";
constexpr QStringView kKeyMapping = u"mapping";
constexpr QStringView kKeyGeneration = u"generation";

// 来源种类与出处的线上取值
constexpr QStringView kKindImage = u"image";
constexpr QStringView kKindVideo = u"video";
constexpr QStringView kKindScene = u"scene";
constexpr QStringView kOriginCustom = u"custom";
constexpr QStringView kOriginWallpaperEngine = u"wallpaper_engine";
constexpr QStringView kOriginSystem = u"system";

/**
 * @brief 字符串字段的校验规则。
 */
struct StringRule
{
    QStringView key;         ///< 字段名
    bool required{true};     ///< 缺失是否失败
    bool allowEmpty{false};  ///< 是否允许空串
    qint32 maxChars{0};      ///< 最大字符数
};

/**
 * @brief 整数字段的校验规则。
 */
struct IntegerRule
{
    QStringView key;      ///< 字段名
    bool required{true};  ///< 缺失是否失败
    qint64 minimum{0};    ///< 下限
    qint64 maximum{0};    ///< 上限
    bool clamp{false};    ///< 越界时钳制（true）还是失败（false）
};

/**
 * @brief 写失败原因并返回 false。
 * @param error 输出位置，可为 nullptr。
 * @param message 失败原因。
 * @return 恒为 false，便于 `return fail(...)`。
 */
bool fail(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
    return false;
}

/**
 * @brief 按规则读取字符串字段。
 * @param object 线上 JSON。
 * @param rule 校验规则。
 * @param out 成功时写入；可选字段缺失时写入空串。
 * @param error 失败原因，可为 nullptr。
 * @return 字段满足规则返回 true。
 */
bool readString(const QJsonObject& object, const StringRule& rule, QString* out, QString* error)
{
    const QJsonValue value = object.value(rule.key);
    if (value.isUndefined())
    {
        if (rule.required)
        {
            return fail(error, QStringLiteral("缺少字段 %1").arg(rule.key));
        }
        out->clear();
        return true;
    }
    if (!value.isString())
    {
        return fail(error, QStringLiteral("字段 %1 不是字符串").arg(rule.key));
    }
    const QString text = value.toString();
    if (text.isEmpty() && !rule.allowEmpty)
    {
        return fail(error, QStringLiteral("字段 %1 为空").arg(rule.key));
    }
    if (text.size() > rule.maxChars)
    {
        return fail(error, QStringLiteral("字段 %1 超过 %2 字符").arg(rule.key).arg(rule.maxChars));
    }
    *out = text;
    return true;
}

/**
 * @brief 按规则读取整数字段。
 * @param object 线上 JSON。
 * @param rule 校验规则。
 * @param out 成功时写入；可选字段缺失时保持原值。
 * @param error 失败原因，可为 nullptr。
 * @return 字段是有限整数且满足范围（或已钳制）返回 true。
 */
bool readInteger(const QJsonObject& object, const IntegerRule& rule, qint64* out, QString* error)
{
    const QJsonValue value = object.value(rule.key);
    if (value.isUndefined())
    {
        return rule.required ? fail(error, QStringLiteral("缺少字段 %1").arg(rule.key)) : true;
    }
    if (!value.isDouble())
    {
        return fail(error, QStringLiteral("字段 %1 不是数值").arg(rule.key));
    }
    const qreal number = value.toDouble();
    // 带小数的值不当整数截断：截断会把 1.9 静默变成 1，掩盖发送端的错误
    if (!std::isfinite(number) || std::floor(number) != number)
    {
        return fail(error, QStringLiteral("字段 %1 不是整数").arg(rule.key));
    }
    const qreal minimum = static_cast<qreal>(rule.minimum);
    const qreal maximum = static_cast<qreal>(rule.maximum);
    if (number < minimum || number > maximum)
    {
        if (!rule.clamp)
        {
            return fail(error, QStringLiteral("字段 %1 超出 %2..%3")
                                   .arg(rule.key)
                                   .arg(rule.minimum)
                                   .arg(rule.maximum));
        }
        *out = number < minimum ? rule.minimum : rule.maximum;
        return true;
    }
    *out = static_cast<qint64>(number);
    return true;
}

/**
 * @brief 取出处的线上字符串。
 * @param origin 出处。
 * @return `custom` / `wallpaper_engine` / `system`。
 */
QString originKey(WallpaperOrigin origin)
{
    switch (origin)
    {
        case WallpaperOrigin::Custom:
            return kOriginCustom.toString();
        case WallpaperOrigin::WallpaperEngine:
            return kOriginWallpaperEngine.toString();
        case WallpaperOrigin::System:
        default:
            return kOriginSystem.toString();
    }
}

/**
 * @brief 把线上字符串解析成出处。
 * @param key 线上字符串。
 * @param origin 成功时写入。
 * @return 认识返回 true（大小写敏感：线上取值由本文件生成，不接受变体）。
 */
bool originFromKey(const QString& key, WallpaperOrigin* origin)
{
    if (key == kOriginCustom)
    {
        *origin = WallpaperOrigin::Custom;
        return true;
    }
    if (key == kOriginWallpaperEngine)
    {
        *origin = WallpaperOrigin::WallpaperEngine;
        return true;
    }
    if (key == kOriginSystem)
    {
        *origin = WallpaperOrigin::System;
        return true;
    }
    return false;
}

/**
 * @brief 解码来源字段（按 `kind` 分派）。
 * @param object 线上 JSON。
 * @param source 成功时写入。
 * @param error 失败原因，可为 nullptr。
 * @return 来源字段齐全、类型正确返回 true。
 */
bool decodeSource(const QJsonObject& object, WallpaperSource* source, QString* error)
{
    QString kind;
    if (!readString(object, StringRule{kKeyKind, true, false, kMaxMonitorKeyChars}, &kind, error))
    {
        return false;
    }
    const StringRule pathRule{kKeyPath, true, false, kMaxWirePathChars};
    if (kind == kKindImage || kind == kKindVideo)
    {
        QString path;
        if (!readString(object, pathRule, &path, error))
        {
            return false;
        }
        if (kind == kKindImage)
        {
            *source = ImageSource{path};
        }
        else
        {
            *source = VideoSource{path};
        }
        return true;
    }
    if (kind == kKindScene)
    {
        SceneSource scene;
        if (!readString(object, StringRule{kKeyProjectDir, true, false, kMaxWirePathChars},
                        &scene.projectDir, error) ||
            !readString(object, StringRule{kKeyPkgPath, false, true, kMaxWirePathChars},
                        &scene.pkgPath, error) ||
            !readString(object, StringRule{kKeyWeAssetsDir, false, true, kMaxWirePathChars},
                        &scene.weAssetsDir, error))
        {
            return false;
        }
        *source = scene;
        return true;
    }
    return fail(error, QStringLiteral("不认识的来源种类：%1").arg(kind.left(kMaxMonitorKeyChars)));
}
}  // namespace

bool wallpaperMethodFromName(const QString& name, WallpaperMethod* method)
{
    // 逐个比对 wallpaperMethodName() 的结果：名字只在一处定义，不会两边各写一份；
    // 上界取 Count 哨兵，追加枚举时反解自动覆盖到新方法
    constexpr qint32 kFirst = static_cast<qint32>(WallpaperMethod::Open);
    constexpr qint32 kLast = static_cast<qint32>(WallpaperMethod::Count) - 1;
    for (qint32 value = kFirst; value <= kLast; ++value)
    {
        const auto candidate = static_cast<WallpaperMethod>(value);
        if (name == wallpaperMethodName(candidate))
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

QString wallpaperErrorCodeKey(WallpaperErrorCode code)
{
    switch (code)
    {
        case WallpaperErrorCode::SourceUnavailable:
            return QStringLiteral("source_unavailable");
        case WallpaperErrorCode::DecodeFailed:
            return QStringLiteral("decode_failed");
        case WallpaperErrorCode::BackendUnavailable:
            return QStringLiteral("backend_unavailable");
        case WallpaperErrorCode::Unsupported:
            return QStringLiteral("unsupported");
        case WallpaperErrorCode::SurfaceInvalid:
        default:
            return QStringLiteral("surface_invalid");
    }
}

QJsonObject encodeDescriptor(const WallpaperDescriptor& descriptor)
{
    QJsonObject object;
    std::visit(
        [&object](const auto& source)
        {
            using Source = std::decay_t<decltype(source)>;
            if constexpr (std::is_same_v<Source, ImageSource>)
            {
                object.insert(kKeyKind, kKindImage.toString());
                object.insert(kKeyPath, source.path);
            }
            else if constexpr (std::is_same_v<Source, VideoSource>)
            {
                object.insert(kKeyKind, kKindVideo.toString());
                object.insert(kKeyPath, source.path);
            }
            else
            {
                static_assert(std::is_same_v<Source, SceneSource>, "新增来源类型必须在这里编码");
                object.insert(kKeyKind, kKindScene.toString());
                object.insert(kKeyProjectDir, source.projectDir);
                object.insert(kKeyPkgPath, source.pkgPath);
                object.insert(kKeyWeAssetsDir, source.weAssetsDir);
            }
        },
        descriptor.source);
    object.insert(kKeyOrigin, originKey(descriptor.origin));
    object.insert(kKeyMonitor, descriptor.monitorKey);
    return object;
}

bool decodeDescriptor(const QJsonObject& object, WallpaperDescriptor* descriptor, QString* error)
{
    if (descriptor == nullptr)
    {
        return fail(error, QStringLiteral("descriptor 输出参数为空"));
    }
    WallpaperDescriptor decoded;
    if (!decodeSource(object, &decoded.source, error))
    {
        return false;
    }
    QString origin;
    if (!readString(object, StringRule{kKeyOrigin, true, false, kMaxMonitorKeyChars}, &origin,
                    error))
    {
        return false;
    }
    if (!originFromKey(origin, &decoded.origin))
    {
        return fail(error, QStringLiteral("不认识的出处：%1").arg(origin));
    }
    if (!readString(object, StringRule{kKeyMonitor, false, true, kMaxMonitorKeyChars},
                    &decoded.monitorKey, error))
    {
        return false;
    }
    *descriptor = decoded;
    return true;
}

QJsonObject encodePlaybackSpec(const PlaybackSpec& spec)
{
    QJsonObject object;
    object.insert(kKeyWidth, spec.logicalSize.width());
    object.insert(kKeyHeight, spec.logicalSize.height());
    object.insert(kKeyDevicePixelRatio, spec.devicePixelRatio);
    object.insert(kKeyBlur, spec.blur);
    object.insert(kKeyMaxFps, spec.maxFps);
    object.insert(kKeyDisplayRefreshHz, spec.displayRefreshHz);
    object.insert(kKeyPresentMode, QString::fromLatin1(backdropPresentModeName(spec.presentMode)));
    object.insert(kKeyBackend, renderBackendPreferenceKey(spec.backend));
    object.insert(kKeyAudioEnabled, spec.audioEnabled);
    object.insert(kKeyAudioVolume, spec.audioVolume);
    return object;
}

bool decodePlaybackSpec(const QJsonObject& object, PlaybackSpec* spec, QString* error)
{
    if (spec == nullptr)
    {
        return fail(error, QStringLiteral("spec 输出参数为空"));
    }
    // 逻辑尺寸：非正数没有可钳制的合理值（钳成 1 会让宿主按 1×1 出帧、掩盖发送端错误），
    // 直接失败；正数的上限按契约钳制
    qint64 width = 0;
    qint64 height = 0;
    if (!readInteger(object, IntegerRule{kKeyWidth, true, 1, kMaxSafeJsonInteger, false}, &width,
                     error) ||
        !readInteger(object, IntegerRule{kKeyHeight, true, 1, kMaxSafeJsonInteger, false}, &height,
                     error))
    {
        return false;
    }
    width = qMin<qint64>(width, kMaxLogicalEdge);
    height = qMin<qint64>(height, kMaxLogicalEdge);

    const QJsonValue dprValue = object.value(kKeyDevicePixelRatio);
    if (dprValue.isUndefined())
    {
        return fail(error, QStringLiteral("缺少字段 %1").arg(kKeyDevicePixelRatio));
    }
    if (!dprValue.isDouble())
    {
        return fail(error, QStringLiteral("字段 %1 不是数值").arg(kKeyDevicePixelRatio));
    }
    const qreal devicePixelRatio = dprValue.toDouble();
    if (!std::isfinite(devicePixelRatio) || !(devicePixelRatio > 0.0))
    {
        return fail(error, QStringLiteral("像素比必须是正数"));
    }

    PlaybackSpec decoded;
    decoded.logicalSize = QSize(static_cast<qint32>(width), static_cast<qint32>(height));
    decoded.devicePixelRatio = qMin(devicePixelRatio, kMaxDevicePixelRatio);

    // 可选数值：缺失用默认值，越界钳制
    qint64 blur = decoded.blur;
    qint64 maxFps = decoded.maxFps;
    qint64 audioVolume = decoded.audioVolume;
    if (!readInteger(object, IntegerRule{kKeyBlur, false, 0, kMaxBackdropBlur, true}, &blur,
                     error) ||
        !readInteger(object, IntegerRule{kKeyMaxFps, false, 1, kMaxBackdropFps, true}, &maxFps,
                     error) ||
        !readInteger(object, IntegerRule{kKeyAudioVolume, false, 0, kMaxBackdropAudioVolume, true},
                     &audioVolume, error))
    {
        return false;
    }
    decoded.blur = static_cast<qint32>(blur);
    decoded.maxFps = static_cast<qint32>(maxFps);
    decoded.audioVolume = static_cast<qint32>(audioVolume);

    // 刷新率：可选、可缺省（旧 dock 不发这个字段）。类型不符、非法或超范围一律按「未知」
    // 处理 —— 它只是性能提示，不值得让整条 updateSpec 失败并把播放打成致命错误
    const QJsonValue refreshValue = object.value(kKeyDisplayRefreshHz);
    if (refreshValue.isDouble())
    {
        const qreal refreshHz = refreshValue.toDouble();
        if (std::isfinite(refreshHz) && refreshHz > 1.0 && refreshHz <= kMaxDisplayRefreshHz)
        {
            decoded.displayRefreshHz = refreshHz;
        }
    }

    // 可选布尔：缺失按「关」处理（旧 dock 发来的 spec 里没有这个字段）
    const QJsonValue audioValue = object.value(kKeyAudioEnabled);
    if (!audioValue.isUndefined())
    {
        if (!audioValue.isBool())
        {
            return fail(error, QStringLiteral("字段 %1 不是布尔值").arg(kKeyAudioEnabled));
        }
        decoded.audioEnabled = audioValue.toBool();
    }

    // 呈现方式：可缺省（旧 dock 不发）；类型不符属于发送端错误，与其他字段一致按失败处理；
    // 未知字符串按 Pixels，保证前向兼容
    const QJsonValue presentValue = object.value(kKeyPresentMode);
    if (!presentValue.isUndefined())
    {
        if (!presentValue.isString())
        {
            return fail(error, QStringLiteral("字段 %1 不是字符串").arg(kKeyPresentMode));
        }
        decoded.presentMode = backdropPresentModeFromName(presentValue.toString());
    }

    const QJsonValue backendValue = object.value(kKeyBackend);
    if (!backendValue.isUndefined())
    {
        if (!backendValue.isString())
        {
            return fail(error, QStringLiteral("字段 %1 不是字符串").arg(kKeyBackend));
        }
        // 不认识的偏好按契约回到 Auto（见 renderBackendPreferenceFromKey）
        decoded.backend = renderBackendPreferenceFromKey(backendValue.toString());
    }
    *spec = decoded;
    return true;
}

QJsonObject encodeSurfaceInfo(const SurfaceInfo& surface)
{
    QJsonObject object;
    object.insert(kKeyMapping, surface.mappingName);
    object.insert(kKeyGeneration, static_cast<qint64>(surface.generation));
    object.insert(kKeyWidth, surface.frameSize.width());
    object.insert(kKeyHeight, surface.frameSize.height());
    return object;
}

bool decodeSurfaceInfo(const QJsonObject& object, SurfaceInfo* surface, QString* error)
{
    if (surface == nullptr)
    {
        return fail(error, QStringLiteral("surface 输出参数为空"));
    }
    SurfaceInfo decoded;
    if (!readString(object, StringRule{kKeyMapping, true, false, kMaxMappingNameChars},
                    &decoded.mappingName, error))
    {
        return false;
    }
    qint64 generation = 0;
    qint64 width = 0;
    qint64 height = 0;
    constexpr qint64 kMaxGeneration = std::numeric_limits<quint32>::max();
    if (!readInteger(object, IntegerRule{kKeyGeneration, true, 0, kMaxGeneration, false},
                     &generation, error) ||
        !readInteger(object, IntegerRule{kKeyWidth, true, 1, kMaxBackdropFramePixels, false},
                     &width, error) ||
        !readInteger(object, IntegerRule{kKeyHeight, true, 1, kMaxBackdropFramePixels, false},
                     &height, error))
    {
        return false;
    }
    if (width * height > kMaxBackdropFramePixels)
    {
        return fail(error, QStringLiteral("帧尺寸 %1×%2 超过 %3 像素上限")
                               .arg(width)
                               .arg(height)
                               .arg(kMaxBackdropFramePixels));
    }
    decoded.generation = static_cast<quint32>(generation);
    decoded.frameSize = QSize(static_cast<qint32>(width), static_cast<qint32>(height));
    *surface = decoded;
    return true;
}
}  // namespace my_dock::wallpaper
