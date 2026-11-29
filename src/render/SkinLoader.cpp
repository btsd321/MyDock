/**
 * @file   SkinLoader.cpp
 * @brief  皮肤数据层实现：目录定位、皮肤扫描、id 校验与加载入口。
 *
 * @details
 * 定位与扫描规则见 docs/skin-format.md §1：
 * - load() 先找用户目录、再找内置资源 `:/skins/<id>`，都没找到才退回代码内置 Default；
 * - availableSkins() 同时扫用户目录与内置资源，各取**一层**子目录名，同名时用户皮肤
 *   覆盖内置皮肤，最后按 id 升序返回。
 * JSON 解析与字段校验在 SkinJson.cpp（detail 命名空间）里，本文件只负责
 * 「用哪个目录」和「目录名能不能当 id」。
 *
 * @note
 * - 只依赖 QtCore + QtGui，不引入 QWidget 与 Win32，保证无 GUI 单测可覆盖。
 * - 皮肤数据层唯一的日志 category `mydock.skin` 在本文件定义，SkinJson.cpp 只是声明。
 * - 用户皮肤解析失败时**不**回退内置同名皮肤（docs/skin-format.md §1），直接退回 Default，
 *   避免用户误以为改的是内置皮肤。
 *
 * @warning 目录名会被拿去拼路径，任何新增的扫描入口都必须过 validateSkinId()。
 */

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMap>
#include <QStandardPaths>
#include <QtGlobal>

#include "core/PathText.hpp"
#include "render/Skin.hpp"
#include "render/SkinJson.hpp"
#include "core/ErrorReport.hpp"
#include "render/SkinLoader.hpp"

Q_LOGGING_CATEGORY(lcSkin, "mydock.skin")

namespace my_dock::render
{
namespace detail
{
using my_dock::core::setError;
}

namespace
{
/**
 * @brief 内置皮肤的资源根路径。
 * @return `:/skins`；该资源目录由 qrc 提供，自定义构建裁掉资源时可能不存在。
 */
QString resourceSkinRoot()
{
    return QStringLiteral(":/skins");
}

/**
 * @brief 去掉路径末尾的分隔符。
 * @param path 资源路径或文件系统路径。
 * @return 去掉末尾 `/` 的路径；只有一个字符时原样返回。
 * @note 资源路径不能用 QDir::cleanPath() 归一化，因此单独实现。
 */
QString stripTrailingSlash(QString path)
{
    while (path.size() > 1 && path.endsWith(QLatin1Char('/')))
    {
        path.chop(1);
    }
    return path;
}

/**
 * @brief 校验皮肤标识能否安全地当成目录名拼接。
 * @param id 待校验的标识。
 * @return 合法时返回空串，否则返回中文原因。
 * @note load() 用它拒绝用户输入，availableSkins() 用它过滤目录名，两侧规则必须一致。
 */
QString validateSkinId(const QString& id)
{
    if (id.isEmpty())
    {
        return QStringLiteral("皮肤标识为空");
    }
    if (id.size() > detail::kMaxIdLength)
    {
        return QStringLiteral("皮肤标识超过 %1 个字符：%2").arg(detail::kMaxIdLength).arg(id);
    }
    // 路径分隔符与冒号会让后面拼出来的路径跳出皮肤根目录（冒号还会变成资源路径）
    if (id.contains(QLatin1Char('\\')) || id.contains(QLatin1Char('/')) ||
        id.contains(QLatin1Char(':')))
    {
        return QStringLiteral("皮肤标识不能包含路径分隔符或冒号：%1").arg(id);
    }
    if (id.contains(QStringLiteral("..")))
    {
        return QStringLiteral("皮肤标识不能包含 \"..\"：%1").arg(id);
    }
    return QString();
}

/**
 * @brief 扫描一个皮肤根目录的一层子目录，把 id 与显示名收集起来。
 * @param root 皮肤根目录（用户目录或 `:/skins`）。
 * @param onlyIfAbsent true 时已存在的 id 不覆盖，用于「用户皮肤优先于同名内置皮肤」。
 * @param skins 收集结果，就地修改；QMap 保证按 id 升序。
 * @note 根目录不存在属于正常情况（内置资源可能还没随程序提供），只记 debug 日志。
 * @note 目录名与 load() 过同一套 validateSkinId()：不合法的 id 留在菜单里只会
 *       「点了就退回 Default」，不如直接跳过并记 warning。
 */
void collectSkins(const QString& root, bool onlyIfAbsent, QMap<QString, SkinInfo>& skins)
{
    const QDir rootDirectory(root);
    if (root.isEmpty() || !rootDirectory.exists())
    {
        qCDebug(lcSkin) << "皮肤根目录不存在，跳过:" << root;
        return;
    }
    const QFileInfoList entries = rootDirectory.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo& entry : entries)
    {
        const QString id = entry.fileName();
        if (id.isEmpty() || (onlyIfAbsent && skins.contains(id)))
        {
            continue;
        }
        const QString invalidReason = validateSkinId(id);
        if (!invalidReason.isEmpty())
        {
            qCWarning(lcSkin) << "跳过不合法的皮肤目录名:" << entry.filePath() << invalidReason;
            continue;
        }
        SkinInfo info;
        info.id = id;
        // 资源路径不能用 absoluteFilePath()（会被拼上当前工作目录），用 filePath() 保留 `:/` 前缀
        info.displayName = detail::readDisplayName(entry.filePath());
        skins.insert(id, info);
    }
}

/**
 * @brief 构造与 docs/skin-format.md §9 一致的默认颜色表。
 * @return 17 个带 Alpha 的状态颜色。
 */
SkinColors defaultColors()
{
    SkinColors colors;
    colors.background = QColor::fromString(QStringLiteral("#CD121216"));
    colors.border = QColor::fromString(QStringLiteral("#26FFFFFF"));
    colors.hover = QColor::fromString(QStringLiteral("#1AFFFFFF"));
    colors.separator = QColor::fromString(QStringLiteral("#3CFFFFFF"));
    colors.text = QColor::fromString(QStringLiteral("#FFE6E6EB"));
    colors.textDim = QColor::fromString(QStringLiteral("#B4A0A0AA"));
    colors.panelBackground = QColor::fromString(QStringLiteral("#D7121216"));
    colors.panelBorder = QColor::fromString(QStringLiteral("#26FFFFFF"));
    colors.selection = QColor::fromString(QStringLiteral("#34FFFFFF"));
    colors.placeholder = QColor::fromString(QStringLiteral("#1EFFFFFF"));
    colors.label = QColor::fromString(QStringLiteral("#EBF2F2F6"));
    colors.labelShadow = QColor::fromString(QStringLiteral("#AA000000"));
    colors.emptyText = QColor::fromString(QStringLiteral("#BEECECF2"));
    colors.pageDot = QColor::fromString(QStringLiteral("#6EFFFFFF"));
    colors.pageDotActive = QColor::fromString(QStringLiteral("#EBFFFFFF"));
    colors.wallpaperFallbackTop = QColor::fromString(QStringLiteral("#F022242A"));
    colors.wallpaperFallbackBottom = QColor::fromString(QStringLiteral("#F80A0B0E"));
    return colors;
}

/**
 * @brief 构造默认运行点（白色圆点、直径 4、外移 6）。
 * @return 与 docs/skin-format.md §6 默认值一致的运行点。
 */
SkinRunDot defaultRunDot()
{
    SkinRunDot runDot;
    runDot.kind = RunDotKind::Dot;
    runDot.color = QColor::fromString(QStringLiteral("#DCFFFFFF"));
    runDot.image = QString();
    runDot.size = 4;
    runDot.offset = 6;
    return runDot;
}
}  // namespace

SkinSpec SkinLoader::defaultSpec()
{
    SkinSpec spec;
    spec.id = QStringLiteral("default");
    spec.displayName = QStringLiteral("默认");
    // opacity / backdrop / metrics 的默认值定义在 Skin.hpp，与 docs/skin-format.md §9 一致
    spec.backgrounds = SkinBackgrounds();
    spec.colors = defaultColors();
    spec.runDot = defaultRunDot();
    return spec;
}

QList<SkinInfo> SkinLoader::availableSkins()
{
    // QMap 按 key 升序，天然满足「按 id 升序」；用户目录先写，内置资源不覆盖同名项
    QMap<QString, SkinInfo> collected;
    collectSkins(userSkinDirectory(), false, collected);
    collectSkins(resourceSkinRoot(), true, collected);
    return collected.values();
}

SkinSpec SkinLoader::load(QStringView id, QString* error)
{
    detail::setError(error, QString());
    const SkinSpec defaults = defaultSpec();
    const QString identifier = id.toString().trimmed();
    const QString invalidReason = validateSkinId(identifier);
    if (!invalidReason.isEmpty())
    {
        qCWarning(lcSkin) << "皮肤标识非法:" << identifier << invalidReason;
        detail::setError(error, invalidReason);
        return defaults;
    }

    // 解析顺序：用户目录优先，其次内置资源；用户皮肤解析失败时直接退回 Default
    const QString userDirectory = userSkinDirectory() + QLatin1Char('/') + identifier;
    if (QDir(userDirectory).exists())
    {
        return loadFromDirectory(userDirectory, error);
    }
    const QString resourceDirectory = resourceSkinRoot() + QLatin1Char('/') + identifier;
    if (QDir(resourceDirectory).exists())
    {
        return loadFromDirectory(resourceDirectory, error);
    }

    const QString message =
        QStringLiteral("未找到皮肤：%1（已查找用户目录与内置资源）").arg(identifier);
    qCWarning(lcSkin) << message;
    detail::setError(error, message);
    return defaults;
}

SkinSpec SkinLoader::loadFromDirectory(const QString& directory, QString* error)
{
    detail::setError(error, QString());
    const SkinSpec defaults = defaultSpec();
    // 目录名即皮肤标识（docs/skin-format.md §2）。这里**不**校验 id：loadFromDirectory 信任
    // 调用方（load() 与 availableSkins() 已经在入口处过 validateSkinId()），
    // 否则单测里 QTemporaryDir 的随机目录名也会被拒绝。
    const QString directoryName = QDir(directory).dirName();
    if (directoryName.isEmpty())
    {
        const QString message =
            QStringLiteral("皮肤目录路径非法：%1").arg(core::toUserPath(directory));
        qCWarning(lcSkin) << message;
        detail::setError(error, message);
        return defaults;
    }

    const bool isResource = directory.startsWith(QLatin1Char(':'));
    const QString baseDirectory = isResource
                                      ? stripTrailingSlash(directory)
                                      : QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    QJsonObject root;
    if (!detail::readSkinObject(baseDirectory, root, error))
    {
        return defaults;
    }
    return detail::specFromObject(root, directoryName, baseDirectory);
}

QString SkinLoader::userSkinDirectory()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty())
    {
        // 极少见：没有可写的数据目录时退回主目录，避免返回相对路径
        qCWarning(lcSkin) << "无法获取本地数据目录，用户皮肤目录退回用户主目录";
        base = QDir::homePath();
    }
    return QDir::cleanPath(base + QStringLiteral("/my_dock/skins"));
}
}  // namespace my_dock::render
