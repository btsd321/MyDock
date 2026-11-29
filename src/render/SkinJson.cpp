/**
 * @file   SkinJson.cpp
 * @brief  皮肤 JSON 解析实现：读 skin.json、校验字段、构造 SkinSpec。
 *
 * @details
 * 校验顺序与降级策略严格按 docs/skin-format.md §8：
 * - 整体失败：skin.json 缺失 / 超过大小上限 / 打开或读取失败 / JSON 解析失败 /
 *   顶层不是对象；
 * - 局部降级：未知键忽略、类型不符用默认值、数值越界钳制、颜色非法用默认值、
 *   图片路径不合规或方向分段不全时整组作废。局部降级只写 qCWarning，不污染 error。
 *
 * @note
 * - 只依赖 QtCore + QtGui，不引入 QWidget / Win32，保证无 GUI 单测可覆盖。
 * - 数值一律先按实数钳制再取整，避免超出 qint32 的直接转换（未定义行为）。
 * - 图片路径在这里解析成资源路径或绝对文件路径（见 Skin.hpp 的约定），绘制层不再判断。
 * - skin.json 限制 1 MiB：皮肤目录用户可写且被热加载监听，超大文件会阻塞 UI 线程。
 *
 * @warning 校验路径里不要抛异常：Qt 事件循环中逃逸的异常会直接 std::terminate。
 */

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QtGlobal>

#include "core/JsonFile.hpp"
#include "core/PathText.hpp"
#include "render/Skin.hpp"
#include "render/SkinJson.hpp"
#include "render/SkinLoader.hpp"

namespace my_dock::render::detail
{
using my_dock::core::setError;

namespace
{
/// 当前支持的 skin.json 格式版本。
constexpr qint32 kSchemaVersion = 1;
/// skin.json 大小上限（字节）：1 MiB 足够描述任何一套皮肤，且不会卡住界面。
constexpr qint64 kMaxSkinJsonBytes = 1024LL * 1024;
/// 背景每个方向的分段数：左、中、右。
constexpr qsizetype kSegmentCount = 3;

// ---- 取值范围：全部来自 docs/skin-format.md，越界一律钳制到边界并记日志 ----
constexpr qint32 kMinOpacity = 0;
constexpr qint32 kMaxOpacity = 100;
constexpr qint32 kMinPadding = 0;
constexpr qint32 kMaxPadding = 96;
constexpr qint32 kMinCornerRadius = 0;
constexpr qint32 kMaxCornerRadius = 48;
constexpr qint32 kMinBorderWidth = 0;
constexpr qint32 kMaxBorderWidth = 4;
constexpr qint32 kMinHoverInset = 0;
constexpr qint32 kMaxHoverInset = 16;
constexpr qint32 kMinHoverRadius = 0;
constexpr qint32 kMaxHoverRadius = 48;
constexpr qint32 kMinSeparatorInset = 0;
constexpr qint32 kMaxSeparatorInset = 48;
constexpr qint32 kMinRunDotSize = 1;
constexpr qint32 kMaxRunDotSize = 32;
constexpr qint32 kMinRunDotOffset = 0;
constexpr qint32 kMaxRunDotOffset = 32;

/**
 * @brief 皮肤描述文件名。
 * @return 固定为 `skin.json`。
 */
QString skinJsonName()
{
    return QStringLiteral("skin.json");
}

/**
 * @brief 读取 JSON 整数，类型不符时回退默认值，越界时钳制到边界。
 * @param object 所在 JSON 对象。
 * @param key 键名。
 * @param fallback 字段缺失或类型错误时使用的默认值。
 * @param minValue 允许的最小值。
 * @param maxValue 允许的最大值。
 * @return 落在 [minValue, maxValue] 之间的整数。
 */
qint32 readInt(const QJsonObject& object, const QString& key, qint32 fallback, qint32 minValue,
               qint32 maxValue)
{
    const QJsonValue value = object.value(key);
    if (value.isUndefined() || value.isNull())
    {
        return fallback;
    }
    if (!value.isDouble())
    {
        qCWarning(lcSkin) << "皮肤字段类型不是数字，使用默认值:" << key << fallback;
        return fallback;
    }
    const qreal raw = value.toDouble();
    if (!qIsFinite(raw))
    {
        qCWarning(lcSkin) << "皮肤字段不是有限数值，使用默认值:" << key << fallback;
        return fallback;
    }
    // 先按实数钳制再取整：超出 qint32 的输入直接转换是未定义行为
    const qreal clamped =
        qBound<qreal>(static_cast<qreal>(minValue), raw, static_cast<qreal>(maxValue));
    const qint32 result = static_cast<qint32>(clamped);
    if (clamped != raw || static_cast<qreal>(result) != clamped)
    {
        qCWarning(lcSkin) << "皮肤字段越界或不是整数，已截断到合法范围:" << key << raw << result;
    }
    return result;
}

/**
 * @brief 读取 JSON 字符串，类型不符时回退默认值。
 * @param object 所在 JSON 对象。
 * @param key 键名。
 * @param fallback 字段缺失或类型错误时使用的默认值。
 * @return 读到的字符串；不做 trim 与长度校验，由调用方按语义处理。
 */
QString readString(const QJsonObject& object, const QString& key, const QString& fallback)
{
    const QJsonValue value = object.value(key);
    if (value.isUndefined() || value.isNull())
    {
        return fallback;
    }
    if (!value.isString())
    {
        qCWarning(lcSkin) << "皮肤字段类型不是字符串，使用默认值:" << key << fallback;
        return fallback;
    }
    return value.toString();
}

/**
 * @brief 读取颜色，非法写法回退默认值。
 * @param object 所在 JSON 对象。
 * @param key 键名。
 * @param fallback 字段缺失或非法时使用的默认颜色。
 * @return 解析出的颜色；只接受 `#RRGGBB` 与 `#AARRGGBB` 两种写法。
 */
QColor readColor(const QJsonObject& object, const QString& key, const QColor& fallback)
{
    const QJsonValue value = object.value(key);
    if (value.isUndefined() || value.isNull())
    {
        return fallback;
    }
    if (!value.isString())
    {
        qCWarning(lcSkin) << "皮肤颜色字段类型不是字符串，使用默认值:" << key;
        return fallback;
    }
    const QString text = value.toString();
    // QColor 也认 "red"、Qt::GlobalColor 名等写法，但契约只允许两种十六进制写法
    static const QRegularExpression pattern(QStringLiteral("^#(?:[0-9A-Fa-f]{6}|[0-9A-Fa-f]{8})$"));
    if (!pattern.match(text).hasMatch())
    {
        qCWarning(lcSkin) << "皮肤颜色写法非法，使用默认值:" << key << text;
        return fallback;
    }
    const QColor color = QColor::fromString(text);
    if (!color.isValid())
    {
        qCWarning(lcSkin) << "皮肤颜色无法解析，使用默认值:" << key << text;
        return fallback;
    }
    return color;
}

/**
 * @brief 取子对象；字段存在但不是对象时记 warning 并返回空对象（即整组用默认值）。
 * @param root 父级 JSON 对象。
 * @param key 键名。
 * @return 子对象；缺失、为 null 或类型不符时返回空对象。
 */
QJsonObject subObject(const QJsonObject& root, const QString& key)
{
    const QJsonValue value = root.value(key);
    if (value.isUndefined() || value.isNull())
    {
        return QJsonObject();
    }
    if (!value.isObject())
    {
        qCWarning(lcSkin) << "皮肤字段不是 JSON 对象，整组用默认值:" << key;
        return QJsonObject();
    }
    return value.toObject();
}

/**
 * @brief 检查 schema 版本，不支持的版本只告警并继续按 1 解析。
 * @param root skin.json 顶层对象。
 */
void warnIfUnsupportedSchema(const QJsonObject& root)
{
    const QJsonValue value = root.value(QStringLiteral("schema"));
    if (value.isUndefined() || value.isNull())
    {
        return;
    }
    if (!value.isDouble())
    {
        qCWarning(lcSkin) << "皮肤 schema 类型不是数字，按 1 解析";
        return;
    }
    const qint32 schema = value.toInt(kSchemaVersion);
    if (schema != kSchemaVersion)
    {
        qCWarning(lcSkin) << "皮肤 schema 不是受支持的版本，按 1 解析:" << schema;
    }
}

/**
 * @brief 解析背景中段的填充方式。
 * @param object 该方向的 JSON 对象。
 * @return `tile` 返回 Tile，其余（含缺失与非法值）返回 Stretch 并记日志。
 */
SegmentFill readFill(const QJsonObject& object)
{
    const QString text = readString(object, QStringLiteral("fill"), QStringLiteral("stretch"));
    if (text == QStringLiteral("stretch"))
    {
        return SegmentFill::Stretch;
    }
    if (text == QStringLiteral("tile"))
    {
        return SegmentFill::Tile;
    }
    qCWarning(lcSkin) << "皮肤背景 fill 取值非法，退回 stretch:" << text;
    return SegmentFill::Stretch;
}

/**
 * @brief 解析背景模糊方式。
 * @param object skin.json 顶层对象。
 * @return `acrylic` 返回 Acrylic，其余（含缺失与非法值）返回 None 并记日志。
 */
BackdropKind readBackdrop(const QJsonObject& object)
{
    const QString text = readString(object, QStringLiteral("backdrop"), QStringLiteral("none"));
    if (text == QStringLiteral("none"))
    {
        return BackdropKind::None;
    }
    if (text == QStringLiteral("acrylic"))
    {
        return BackdropKind::Acrylic;
    }
    qCWarning(lcSkin) << "皮肤 backdrop 取值非法，退回 none:" << text;
    return BackdropKind::None;
}

/**
 * @brief 把 skin.json 里的图片路径解析为可读取的资源路径或绝对路径。
 * @param baseDirectory 皮肤目录（`:/skins/<id>` 或用户目录的绝对路径）。
 * @param raw skin.json 里写的相对路径；空串表示该段未配置。
 * @param field 字段名（含方向），只用于日志。
 * @return 解析后的路径；空串表示该图片不可用，原因已记日志。
 */
QString resolveImagePath(const QString& baseDirectory, const QString& raw, const QString& field)
{
    if (raw.isEmpty())
    {
        return QString();
    }
    // 绝对路径与 `:` 开头的资源路径都会让皮肤读到自身目录以外的文件，一律拒绝
    if (raw.startsWith(QLatin1Char(':')) || QDir::isAbsolutePath(raw))
    {
        qCWarning(lcSkin) << "皮肤图片必须使用相对路径:" << field << raw;
        return QString();
    }
    const QString cleaned = QDir::cleanPath(raw);
    // 只拒绝真正的上级路径分量；`..bg.png` 这类文件名是合法的
    if (cleaned == QStringLiteral("..") || cleaned.startsWith(QStringLiteral("../")))
    {
        qCWarning(lcSkin) << "皮肤图片路径越出皮肤目录，已作废:" << field << raw;
        return QString();
    }
    if (QFileInfo(cleaned).suffix().compare(QStringLiteral("png"), Qt::CaseInsensitive) != 0)
    {
        qCWarning(lcSkin) << "皮肤图片只接受 .png 扩展名:" << field << raw;
        return QString();
    }
    const QString resolved = baseDirectory + QLatin1Char('/') + cleaned;
    const QFileInfo info(resolved);
    // 用 isFile() 而不是 exists()：目录名也可以以 .png 结尾
    if (!info.isFile())
    {
        qCWarning(lcSkin) << "皮肤图片不存在或不是文件:" << field << raw;
        return QString();
    }
    if (info.size() <= 0)
    {
        // 0 字节 PNG 能通过存在性检查但必然解码失败，会让绘制层按「有图片」走
        qCWarning(lcSkin) << "皮肤图片是空文件，视为不可用:" << field << raw;
        return QString();
    }
    return resolved;
}

/**
 * @brief 解析单个方向的三段背景。
 * @param object 该方向的 JSON 对象。
 * @param baseDirectory 皮肤目录，用于解析图片路径。
 * @param directionName 方向名（bottom / top / left / right），只用于日志。
 * @return 三段齐全且图片都可读时返回解析结果；否则返回空背景，原因已记日志。
 */
SkinBackground readBackground(const QJsonObject& object, const QString& baseDirectory,
                              const QString& directionName)
{
    SkinBackground background;
    const QString rawLeft = readString(object, QStringLiteral("left"), QString());
    const QString rawMiddle = readString(object, QStringLiteral("middle"), QString());
    const QString rawRight = readString(object, QStringLiteral("right"), QString());

    const qsizetype configured = static_cast<qsizetype>(!rawLeft.isEmpty()) +
                                 static_cast<qsizetype>(!rawMiddle.isEmpty()) +
                                 static_cast<qsizetype>(!rawRight.isEmpty());
    if (configured == 0)
    {
        // 三段全空：该方向没有配图，交给绘制层按颜色兜底，不算异常配置
        return SkinBackground();
    }
    if (configured != kSegmentCount)
    {
        // 半套三段图会让 dock 边缘错位，整组作废比补齐更安全
        qCWarning(lcSkin) << "皮肤某方向只配置了部分分段，整组作废:" << directionName << configured;
        return SkinBackground();
    }

    background.fill = readFill(object);
    background.left =
        resolveImagePath(baseDirectory, rawLeft, directionName + QStringLiteral(".left"));
    background.middle =
        resolveImagePath(baseDirectory, rawMiddle, directionName + QStringLiteral(".middle"));
    background.right =
        resolveImagePath(baseDirectory, rawRight, directionName + QStringLiteral(".right"));
    if (!background.isComplete())
    {
        qCWarning(lcSkin) << "皮肤某方向有图片不可用，整组作废:" << directionName;
        return SkinBackground();
    }
    return background;
}

/**
 * @brief 解析 metrics 段，缺失字段保留默认值。
 * @param object metrics 子对象。
 * @return 钳制到合法范围的尺寸与间距。
 */
SkinMetrics readMetrics(const QJsonObject& object)
{
    SkinMetrics metrics;
    metrics.mainAxisPadding = readInt(object, QStringLiteral("mainAxisPadding"),
                                      metrics.mainAxisPadding, kMinPadding, kMaxPadding);
    metrics.crossAxisPadding = readInt(object, QStringLiteral("crossAxisPadding"),
                                       metrics.crossAxisPadding, kMinPadding, kMaxPadding);
    metrics.iconSpacing = readInt(object, QStringLiteral("iconSpacing"), metrics.iconSpacing,
                                  kMinPadding, kMaxPadding);
    metrics.cornerRadius = readInt(object, QStringLiteral("cornerRadius"), metrics.cornerRadius,
                                   kMinCornerRadius, kMaxCornerRadius);
    metrics.borderWidth = readInt(object, QStringLiteral("borderWidth"), metrics.borderWidth,
                                  kMinBorderWidth, kMaxBorderWidth);
    metrics.hoverInset = readInt(object, QStringLiteral("hoverInset"), metrics.hoverInset,
                                 kMinHoverInset, kMaxHoverInset);
    metrics.hoverRadius = readInt(object, QStringLiteral("hoverRadius"), metrics.hoverRadius,
                                  kMinHoverRadius, kMaxHoverRadius);
    metrics.separatorInset =
        readInt(object, QStringLiteral("separatorInset"), metrics.separatorInset,
                kMinSeparatorInset, kMaxSeparatorInset);
    metrics.separatorThickness = readInt(
        object, QStringLiteral("separatorThickness"), metrics.separatorThickness,
        render::SkinMetrics::kMinSeparatorThickness, render::SkinMetrics::kMaxSeparatorThickness);
    return metrics;
}

/**
 * @brief 解析 colors 段，缺失或非法字段回退默认颜色。
 * @param object colors 子对象。
 * @param fallback 默认颜色表，用作缺失字段的兜底。
 * @return 合并后的颜色表。
 */
SkinColors readColors(const QJsonObject& object, const SkinColors& fallback)
{
    SkinColors colors = fallback;
    colors.background = readColor(object, QStringLiteral("background"), fallback.background);
    colors.border = readColor(object, QStringLiteral("border"), fallback.border);
    colors.hover = readColor(object, QStringLiteral("hover"), fallback.hover);
    colors.separator = readColor(object, QStringLiteral("separator"), fallback.separator);
    colors.text = readColor(object, QStringLiteral("text"), fallback.text);
    colors.textDim = readColor(object, QStringLiteral("textDim"), fallback.textDim);
    colors.panelBackground =
        readColor(object, QStringLiteral("panelBackground"), fallback.panelBackground);
    colors.panelBorder = readColor(object, QStringLiteral("panelBorder"), fallback.panelBorder);
    colors.selection = readColor(object, QStringLiteral("selection"), fallback.selection);
    colors.placeholder = readColor(object, QStringLiteral("placeholder"), fallback.placeholder);
    colors.label = readColor(object, QStringLiteral("label"), fallback.label);
    colors.labelShadow = readColor(object, QStringLiteral("labelShadow"), fallback.labelShadow);
    colors.emptyText = readColor(object, QStringLiteral("emptyText"), fallback.emptyText);
    colors.pageDot = readColor(object, QStringLiteral("pageDot"), fallback.pageDot);
    colors.pageDotActive =
        readColor(object, QStringLiteral("pageDotActive"), fallback.pageDotActive);
    colors.wallpaperFallbackTop =
        readColor(object, QStringLiteral("wallpaperFallbackTop"), fallback.wallpaperFallbackTop);
    colors.wallpaperFallbackBottom = readColor(object, QStringLiteral("wallpaperFallbackBottom"),
                                               fallback.wallpaperFallbackBottom);
    return colors;
}

/**
 * @brief 解析 runDot 段。
 * @param object runDot 子对象。
 * @param baseDirectory 皮肤目录，用于解析图片路径。
 * @param fallback 默认运行点，用作缺失字段的兜底。
 * @return 运行点配置；`kind` 为 image 但图片不可用时退回圆点并记日志。
 */
SkinRunDot readRunDot(const QJsonObject& object, const QString& baseDirectory,
                      const SkinRunDot& fallback)
{
    SkinRunDot runDot = fallback;
    const QString kindText = readString(object, QStringLiteral("kind"), QStringLiteral("dot"));
    if (kindText == QStringLiteral("dot"))
    {
        runDot.kind = RunDotKind::Dot;
    }
    else if (kindText == QStringLiteral("image"))
    {
        runDot.kind = RunDotKind::Image;
    }
    else
    {
        qCWarning(lcSkin) << "皮肤运行点 kind 取值非法，退回 dot:" << kindText;
        runDot.kind = RunDotKind::Dot;
    }

    runDot.color = readColor(object, QStringLiteral("color"), fallback.color);
    runDot.size =
        readInt(object, QStringLiteral("size"), fallback.size, kMinRunDotSize, kMaxRunDotSize);
    runDot.offset = readInt(object, QStringLiteral("offset"), fallback.offset, kMinRunDotOffset,
                            kMaxRunDotOffset);

    if (runDot.kind == RunDotKind::Image)
    {
        // dot 模式忽略 image 字段，只有 image 模式才解析路径
        runDot.image =
            resolveImagePath(baseDirectory, readString(object, QStringLiteral("image"), QString()),
                             QStringLiteral("runDot.image"));
        if (runDot.image.isEmpty())
        {
            qCWarning(lcSkin) << "皮肤运行点声明为 image 但图片不可用，退回圆点";
            runDot.kind = RunDotKind::Dot;
        }
    }
    return runDot;
}
}  // namespace

QString normalizedDisplayName(const QString& rawName, const QString& fallbackId)
{
    QString name = rawName.trimmed();
    if (name.isEmpty())
    {
        return fallbackId;
    }
    if (name.size() > kMaxIdLength)
    {
        qCWarning(lcSkin) << "皮肤显示名超过上限，已截断:" << name.size() << kMaxIdLength;
        name = name.left(kMaxIdLength);
    }
    return name;
}

bool readSkinObject(const QString& baseDirectory, QJsonObject& root, QString* error)
{
    const QString jsonPath = baseDirectory + QLatin1Char('/') + skinJsonName();
    const core::JsonFileResult read = core::readJsonObjectFile(jsonPath, kMaxSkinJsonBytes);
    switch (read.status)
    {
        case core::JsonFileStatus::Ok:
            break;
        case core::JsonFileStatus::Missing:
            setError(
                error,
                QStringLiteral("皮肤目录缺少 skin.json：%1").arg(core::toUserPath(baseDirectory)));
            return false;
        case core::JsonFileStatus::OpenFailed:
        case core::JsonFileStatus::ReadFailed:
            setError(error, QStringLiteral("无法读取皮肤配置：%1").arg(core::toUserPath(jsonPath)));
            return false;
        case core::JsonFileStatus::TooLarge:
            setError(error, QStringLiteral("皮肤配置过大（%1 字节，上限 %2 字节）：%3")
                                .arg(read.size)
                                .arg(kMaxSkinJsonBytes)
                                .arg(core::toUserPath(jsonPath)));
            return false;
        case core::JsonFileStatus::ParseFailed:
            setError(error, QStringLiteral("皮肤配置解析失败：%1（偏移 %2）")
                                .arg(read.detail)
                                .arg(read.offset));
            return false;
        case core::JsonFileStatus::NotObject:
            setError(
                error,
                QStringLiteral("皮肤配置根节点不是 JSON 对象：%1").arg(core::toUserPath(jsonPath)));
            return false;
    }

    root = read.object;
    return true;
}

SkinSpec specFromObject(const QJsonObject& root, const QString& directoryName,
                        const QString& baseDirectory)
{
    const SkinSpec defaults = SkinLoader::defaultSpec();
    SkinSpec spec = defaults;
    // 目录名才是皮肤标识：JSON 里的 id 只用于发现「用户改错了目录名」
    spec.id = directoryName;
    const QString declaredId = readString(root, QStringLiteral("id"), directoryName);
    if (declaredId != directoryName)
    {
        qCWarning(lcSkin) << "皮肤 id 与目录名不一致，以目录名为准:" << declaredId << directoryName;
    }
    spec.displayName = normalizedDisplayName(
        readString(root, QStringLiteral("name"), directoryName), directoryName);

    // schema 只用于提示：不认识的版本仍按 1 解析，未知键由 QJsonObject 自然忽略
    warnIfUnsupportedSchema(root);

    spec.opacity =
        readInt(root, QStringLiteral("opacity"), defaults.opacity, kMinOpacity, kMaxOpacity);
    spec.backdrop = readBackdrop(root);
    spec.metrics = readMetrics(subObject(root, QStringLiteral("metrics")));

    const QJsonObject backgrounds = subObject(root, QStringLiteral("backgrounds"));
    spec.backgrounds.bottom = readBackground(subObject(backgrounds, QStringLiteral("bottom")),
                                             baseDirectory, QStringLiteral("bottom"));
    spec.backgrounds.top = readBackground(subObject(backgrounds, QStringLiteral("top")),
                                          baseDirectory, QStringLiteral("top"));
    spec.backgrounds.left = readBackground(subObject(backgrounds, QStringLiteral("left")),
                                           baseDirectory, QStringLiteral("left"));
    spec.backgrounds.right = readBackground(subObject(backgrounds, QStringLiteral("right")),
                                            baseDirectory, QStringLiteral("right"));

    spec.colors = readColors(subObject(root, QStringLiteral("colors")), defaults.colors);
    spec.runDot =
        readRunDot(subObject(root, QStringLiteral("runDot")), baseDirectory, defaults.runDot);
    return spec;
}

QString readDisplayName(const QString& directory)
{
    const QString id = QFileInfo(directory).fileName();
    const QString jsonPath = directory + QLatin1Char('/') + skinJsonName();
    const core::JsonFileResult read = core::readJsonObjectFile(jsonPath, kMaxSkinJsonBytes);
    switch (read.status)
    {
        case core::JsonFileStatus::Ok:
            break;
        case core::JsonFileStatus::Missing:
            qCDebug(lcSkin) << "皮肤目录没有 skin.json，显示名退回目录名:" << directory;
            return id;
        case core::JsonFileStatus::TooLarge:
            qCWarning(lcSkin) << "皮肤配置过大，显示名退回目录名:" << directory << read.size;
            return id;
        case core::JsonFileStatus::OpenFailed:
            qCWarning(lcSkin) << "皮肤配置无法读取，显示名退回目录名:" << directory;
            return id;
        case core::JsonFileStatus::ReadFailed:
        case core::JsonFileStatus::ParseFailed:
        case core::JsonFileStatus::NotObject:
            qCWarning(lcSkin) << "皮肤配置无法解析，显示名退回目录名:" << directory;
            return id;
    }

    return normalizedDisplayName(readString(read.object, QStringLiteral("name"), QString()), id);
}
}  // namespace my_dock::render::detail
