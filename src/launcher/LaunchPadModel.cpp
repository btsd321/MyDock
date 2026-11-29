/**
 * @file   LaunchPadModel.cpp
 * @brief  启动台数据层实现：索引扫描、关键词过滤与设置持久化。
 *
 * @details
 * 职责分三段：
 * - 索引：扫描开始菜单（递归）、桌面（单层）与 PATH（单层 *.exe），
 *   生成 LaunchEntry 并按「启动次数降序、名称升序」排序。
 * - 过滤：按「完全匹配 > 前缀 > 首字母缩写/拼音 > 子串」四档打分，
 *   同档再按启动次数与名称排序，保证结果稳定可测。
 * - 持久化：设置与启动计数以 QSaveFile 原子写入单个 JSON（供测试与非 GUI 调用方使用）。
 *
 * @note
 * - 本文件只依赖 QtCore，不引入 Widgets / Win32：`.lnk` 与 `.url` 的显示名
 *   直接取文件名，不去解析 COM 目标，避免数据层依赖 shell 快捷方式接口。
 * - 索引结果不落盘，每次 rebuildIndex() 重新扫描，避免开始菜单变化后显示过期条目。
 * - 条目 target 统一存 Qt 形式（`/` 分隔）的规范化绝对路径，id 由
 *   target 的小写形式取 SHA-1 前 16 位十六进制，跨进程稳定。
 *
 * @warning 拼音首字母表是静态常量表（PinyinTable.cpp），不要在过滤路径里重建。
 */
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFileInfoList>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>
#include <QtGlobal>
#include <algorithm>
#include <limits>
#include <utility>

#include "launcher/LaunchPadModel.hpp"
#include "launcher/PinyinTable.hpp"

Q_LOGGING_CATEGORY(lcLauncher, "mydock.launcher")

namespace my_dock::launcher
{
namespace
{
/// 配置格式版本，字段结构变化时递增。
constexpr qint32 kConfigVersion = 1;
/// 条目 id 取 SHA-1 十六进制串的前若干位：16 位十六进制即 64 bit，碰撞概率可忽略。
constexpr qsizetype kIdHexLength = 16;
/// PATH 扫描收录上限：系统 PATH 很长，不设上限会让索引爆炸到上万条。
constexpr qsizetype kMaxPathEntries = 500;
/// 启动计数上限：达到 int32 上限后不再自增，避免溢出成负数把常用条目排到最后。
constexpr qint32 kMaxLaunchCount = std::numeric_limits<qint32>::max();
// 模糊强度、图标尺寸、槽位倍率、放置区域与不透明度的钳制上下限全部来自契约头
// （LaunchPadModel.hpp 的 kMin* / kMax* 常量）：这里与 LaunchPadItemsStore 共用同一份口径，
// 不在本文件另写一遍。
/// 配置文件名。
const char kConfigFileName[] = "launchpad.json";

// ---- JSON 键名：读写共用，用函数返回 QStringLiteral 而不是命名空间级 QString 常量 ----
QString keyVersion()
{
    return QStringLiteral("version");
}

QString keySettings()
{
    return QStringLiteral("settings");
}

QString keyLaunchCounts()
{
    return QStringLiteral("launchCounts");
}

QString keyIconSize()
{
    return QStringLiteral("iconSize");
}

QString keyAreaPercent()
{
    return QStringLiteral("areaPercent");
}

QString keyCellSizePercent()
{
    return QStringLiteral("cellSizePercent");
}

QString keyShowNames()
{
    return QStringLiteral("showNames");
}

QString keyBackgroundPath()
{
    return QStringLiteral("backgroundPath");
}

QString keyBackgroundBlur()
{
    return QStringLiteral("backgroundBlur");
}

QString keyBackgroundOpacity()
{
    return QStringLiteral("backgroundOpacity");
}

/**
 * @brief 写入错误描述（调用方未请求错误文本时静默忽略）。
 * @param error 可选的错误输出参数。
 * @param message 错误描述；传空串表示清空上一次的错误。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 判断文件后缀是否为可启动的条目类型。
 * @param suffix 不带点号的后缀。
 * @return `.lnk` / `.url` / `.exe` 返回 true，大小写不敏感。
 */
bool isLaunchableSuffix(const QString& suffix)
{
    const QString lower = suffix.toLower();
    return lower == QStringLiteral("lnk") || lower == QStringLiteral("url") ||
           lower == QStringLiteral("exe");
}

/**
 * @brief 把路径规范化为 Qt 形式的绝对路径。
 * @param path 原始路径，可为相对路径。
 * @return 统一 `/` 分隔的绝对路径；空输入返回空串。
 * @note 规范化后再派生的 id 才能跨会话稳定：同一文件的不同写法要收敛到同一串。
 */
QString normalizedPath(const QString& path)
{
    if (path.isEmpty())
    {
        return QString();
    }
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

/**
 * @brief 由规范化 target 派生稳定的条目 id。
 * @param target 规范化后的绝对路径。
 * @return SHA-1 十六进制前 16 位；target 为空时返回空串。
 * @note 用 QCryptographicHash 而不是 QString::hash：后者带进程级随机种子，
 *       同一路径换进程后会得到不同 id，启动计数就丢了。
 */
QString entryId(const QString& target)
{
    if (target.isEmpty())
    {
        return QString();
    }
    const QByteArray digest =
        QCryptographicHash::hash(target.toLower().toUtf8(), QCryptographicHash::Sha1).toHex();
    return QString::fromLatin1(digest.left(kIdHexLength));
}

/**
 * @brief 把 .lnk / .url 解析成最终目标。
 * @param info 快捷方式文件信息。
 * @param resolver 解析器；为空或不是快捷方式时保留原路径。
 * @return 目标路径；URL 等非文件目标原样返回，不会被拼成本地路径。
 */
QString resolvedTarget(const QFileInfo& info,
                       const std::function<QString(const QString&)>& resolver)
{
    const QString path = normalizedPath(info.absoluteFilePath());
    const QString suffix = info.suffix().toLower();
    if (resolver && (suffix == QStringLiteral("lnk") || suffix == QStringLiteral("url")))
    {
        const QString resolved = resolver(path);
        if (!resolved.isEmpty())
        {
            // http(s)/shell: 这类非文件目标不能被 QFileInfo 拼成本地路径
            const QFileInfo resolvedInfo(resolved);
            return resolvedInfo.isAbsolute() ? normalizedPath(resolved) : resolved;
        }
    }
    return path;
}

/// 只保留可执行文件，并过滤卸载入口与 Windows 自带组件/系统工具。
bool isUserApplication(const QString& name, const QString& target)
{
    if (!target.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive))
    {
        return false;
    }
    const QString lowerName = name.toLower();
    const QString lowerTarget = target.toLower();
    if (lowerName.contains(QStringLiteral("卸载")) ||
        lowerName.contains(QStringLiteral("uninstall")) ||
        lowerTarget.contains(QStringLiteral("unins")))
    {
        return false;
    }
    const QString systemRoot = qEnvironmentVariable("SystemRoot");
    if (!systemRoot.isEmpty())
    {
        const QString windowsDir = QDir::cleanPath(systemRoot).toLower();
        if (QDir::cleanPath(target).toLower().startsWith(windowsDir + QLatin1Char('/')))
        {
            return false;
        }
    }
    return true;
}

/**
 * @brief 由文件信息构造条目。
 * @param info 已定位到具体文件的文件信息。
 * @param source 条目来源（开始菜单 / 桌面 / PATH）。
 * @param resolver 快捷方式解析器；为空时保留 .lnk/.url 原路径。
 * @return 填好 id / name / target / source 的条目。
 * @note 显示名只取文件名；目标是否解析由调用方注入的 resolver 决定，数据层不依赖 Win32。
 */
LaunchEntry makeEntry(const QFileInfo& info, EntrySource source,
                      const std::function<QString(const QString&)>& resolver)
{
    LaunchEntry entry;
    entry.target = resolvedTarget(info, resolver);
    entry.id = entryId(entry.target);
    entry.name = info.completeBaseName().trimmed();
    if (entry.name.isEmpty())
    {
        // 极少数文件（例如以点开头的隐藏文件）没有 base name，退回完整文件名
        entry.name = info.fileName();
    }
    entry.source = source;
    return entry;
}

/**
 * @brief 把候选条目追加进索引，同时按 target 去重。
 * @param entries 目标索引列表。
 * @param seenTargets 已收录 target 的小写集合，用于去重。
 * @param entry 候选条目。
 * @return 新收录返回 true；重复或字段缺失返回 false。
 */
bool appendEntry(QList<LaunchEntry>& entries, QSet<QString>& seenTargets, LaunchEntry entry,
                 bool filter)
{
    // 没有解析器时快捷方式仍是 .lnk 路径：不要因为过滤把整个开始菜单清空
    const bool unresolvedShortcut =
        entry.target.endsWith(QStringLiteral(".lnk"), Qt::CaseInsensitive) ||
        entry.target.endsWith(QStringLiteral(".url"), Qt::CaseInsensitive);
    if (entry.target.isEmpty() || entry.name.isEmpty() ||
        (filter && !unresolvedShortcut && !isUserApplication(entry.name, entry.target)))
    {
        return false;
    }
    const QString key = entry.target.toLower();
    if (seenTargets.contains(key))
    {
        return false;
    }
    seenTargets.insert(key);
    entries.append(std::move(entry));
    return true;
}

/**
 * @brief 递归扫描一个开始菜单根目录。
 * @param root 根目录。
 * @param entries 目标索引列表。
 * @param seenTargets 去重集合。
 * @note 目录不存在或不可读时只记日志，不中断整体扫描。
 */
void scanProgramsRoot(const QString& root, QList<LaunchEntry>& entries, QSet<QString>& seenTargets,
                      const std::function<QString(const QString&)>& resolver, bool filter)
{
    const QFileInfo rootInfo(root);
    if (!rootInfo.exists() || !rootInfo.isDir())
    {
        qCInfo(lcLauncher) << "start menu directory missing, skipped:"
                           << QDir::toNativeSeparators(root);
        return;
    }
    if (!rootInfo.isReadable())
    {
        qCWarning(lcLauncher) << "start menu directory unreadable, skipped:"
                              << QDir::toNativeSeparators(root);
        return;
    }
    QDirIterator iterator(root, QDir::Files, QDirIterator::Subdirectories);
    while (iterator.hasNext())
    {
        iterator.next();
        const QFileInfo info = iterator.fileInfo();
        if (!isLaunchableSuffix(info.suffix()))
        {
            continue;
        }
        appendEntry(entries, seenTargets, makeEntry(info, EntrySource::Programs, resolver), filter);
    }
}

/**
 * @brief 扫描一个桌面根目录（只取当前层）。
 * @param root 根目录。
 * @param entries 目标索引列表。
 * @param seenTargets 去重集合。
 */
void scanDesktopRoot(const QString& root, QList<LaunchEntry>& entries, QSet<QString>& seenTargets,
                     const std::function<QString(const QString&)>& resolver, bool filter)
{
    const QDir dir(root);
    if (!dir.exists())
    {
        qCInfo(lcLauncher) << "desktop directory missing, skipped:"
                           << QDir::toNativeSeparators(root);
        return;
    }
    const QFileInfoList files = dir.entryInfoList(QDir::Files, QDir::NoSort);
    for (const QFileInfo& info : files)
    {
        if (!isLaunchableSuffix(info.suffix()))
        {
            continue;
        }
        appendEntry(entries, seenTargets, makeEntry(info, EntrySource::Desktop, resolver), filter);
    }
}

/**
 * @brief 扫描 PATH 目录里的可执行文件（只取当前层）。
 * @param pathDirs PATH 拆分后的目录列表。
 * @param entries 目标索引列表。
 * @param seenTargets 去重集合。
 * @note 同名 exe 只收录第一个（PATH 靠前的优先），总数不超过 kMaxPathEntries。
 */
void scanPathDirs(const QStringList& pathDirs, QList<LaunchEntry>& entries,
                  QSet<QString>& seenTargets,
                  const std::function<QString(const QString&)>& resolver, bool filter)
{
    QSet<QString> seenNames;
    qsizetype added = 0;
    for (const QString& root : pathDirs)
    {
        if (added >= kMaxPathEntries)
        {
            break;
        }
        const QDir dir(root);
        if (!dir.exists())
        {
            // PATH 里常有已卸载软件留下的目录，属于正常情况，只记 debug
            qCDebug(lcLauncher) << "PATH directory missing, skipped:"
                                << QDir::toNativeSeparators(root);
            continue;
        }
        // 让 QDir 直接按 *.exe 过滤，避免为目录里成百上千个无关文件建 QFileInfo；
        // 后缀判断保留在后面做兜底（个别平台的名字过滤是大小写敏感的）
        const QFileInfoList files =
            dir.entryInfoList({QStringLiteral("*.exe")}, QDir::Files, QDir::NoSort);
        for (const QFileInfo& info : files)
        {
            if (added >= kMaxPathEntries)
            {
                break;
            }
            if (info.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) != 0)
            {
                continue;
            }
            const QString nameKey = info.fileName().toLower();
            if (seenNames.contains(nameKey))
            {
                continue;
            }
            // 先占用同名配额：target 若已被开始菜单收录，后续同名 exe 也没有收录价值
            seenNames.insert(nameKey);
            if (!appendEntry(entries, seenTargets, makeEntry(info, EntrySource::Path, resolver),
                             filter))
            {
                continue;
            }
            ++added;
        }
    }
}

/**
 * @brief 系统默认的开始菜单根目录。
 * @return 用户开始菜单与公共开始菜单的 Programs 目录。
 * @note 不在这里判断存在性：目录缺失由扫描函数记日志后跳过。
 *       用户侧直接问 QStandardPaths（Windows 上即
 *       %APPDATA%\Microsoft\Windows\Start Menu\Programs）；公共侧 Qt 不单独给出，
 *       用 %ProgramData% 派生，不写死盘符。
 */
QStringList defaultProgramRoots()
{
    QStringList roots;
    const QString userPrograms =
        QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
    if (!userPrograms.isEmpty())
    {
        roots.append(QDir::fromNativeSeparators(userPrograms));
    }
    // 个别平台会把多个位置都列出来，这里只补 QStandardPaths 自己列出的额外界
    const QStringList standardPrograms =
        QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);
    for (const QString& root : standardPrograms)
    {
        const QString normalized = QDir::fromNativeSeparators(root);
        if (!normalized.isEmpty() && !roots.contains(normalized))
        {
            roots.append(normalized);
        }
    }
    const QString programData = qEnvironmentVariable("PROGRAMDATA");
    if (!programData.isEmpty())
    {
        const QDir base(QDir::fromNativeSeparators(programData));
        const QString publicPrograms =
            base.absoluteFilePath(QStringLiteral("Microsoft/Windows/Start Menu/Programs"));
        if (!roots.contains(publicPrograms))
        {
            roots.append(publicPrograms);
        }
    }
    return roots;
}

/**
 * @brief 推导公共桌面路径。
 * @return 公共桌面绝对路径；两个相关环境变量都缺失时返回空串。
 * @note 先看 %PUBLIC%，再看 %SystemDrive%\Users\Public，避免写死盘符。
 */
QString publicDesktopPath()
{
    const QString publicDir = qEnvironmentVariable("PUBLIC");
    if (!publicDir.isEmpty())
    {
        return QDir(QDir::fromNativeSeparators(publicDir))
            .absoluteFilePath(QStringLiteral("Desktop"));
    }
    const QString systemDrive = qEnvironmentVariable("SystemDrive");
    if (!systemDrive.isEmpty())
    {
        return QDir(QDir::fromNativeSeparators(systemDrive))
            .absoluteFilePath(QStringLiteral("Users/Public/Desktop"));
    }
    return QString();
}

/**
 * @brief 系统默认的桌面根目录。
 * @return 当前用户桌面与公共桌面。
 * @note 公共桌面用 %PUBLIC%，缺失时退回 %SystemDrive%\Users\Public\Desktop；
 *       两者都没有时放弃公共桌面，不写死盘符。
 */
QStringList defaultDesktopRoots()
{
    QStringList roots;
    const QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    if (!desktop.isEmpty())
    {
        roots.append(QDir::fromNativeSeparators(desktop));
    }
    const QString publicDesktop = publicDesktopPath();
    if (!publicDesktop.isEmpty() && !roots.contains(publicDesktop))
    {
        roots.append(publicDesktop);
    }
    return roots;
}

/**
 * @brief 系统默认的 PATH 目录列表。
 * @return 去掉引号与空项后的目录列表。
 * @note 用 QDir::listSeparator() 拆分而不是硬编码分号；Windows 的 PATH 里常带
 *       引号（例如 "C:\Program Files\...\bin"），拆开后要去掉引号再收录。
 */
QStringList defaultPathDirs()
{
    QStringList dirs;
    const QString path = qEnvironmentVariable("PATH");
    const QStringList parts = path.split(QDir::listSeparator(), Qt::SkipEmptyParts);
    for (const QString& part : parts)
    {
        QString trimmed = part.trimmed();
        if (trimmed.size() >= 2 && trimmed.startsWith(QLatin1Char('"')) &&
            trimmed.endsWith(QLatin1Char('"')))
        {
            trimmed = trimmed.mid(1, trimmed.size() - 2).trimmed();
        }
        if (trimmed.isEmpty())
        {
            continue;
        }
        const QString normalized = QDir::fromNativeSeparators(trimmed);
        if (!dirs.contains(normalized))
        {
            dirs.append(normalized);
        }
    }
    return dirs;
}

/**
 * @brief 读取 JSON 里的整数，类型不对或超出 qint32 范围时回退默认值。
 * @param object 配置对象。
 * @param key 键名。
 * @param fallback 字段缺失或类型错误时使用的默认值。
 * @return 读到的整数；值域检查交给 clampLaunchPadSettings()，这里只保证转换安全。
 */
qint32 rawInt(const QJsonObject& object, const QString& key, qint32 fallback)
{
    const QJsonValue value = object.value(key);
    if (!value.isDouble())
    {
        return fallback;
    }
    const qreal raw = value.toDouble();
    if (!qIsFinite(raw) || raw <= std::numeric_limits<qint32>::min() ||
        raw >= std::numeric_limits<qint32>::max())
    {
        // 非有限值或超出 int32 的输入按缺失处理，避免 double → qint32 的未定义行为
        return fallback;
    }
    return static_cast<qint32>(raw);
}

/**
 * @brief 从 JSON 还原设置，缺失或非法字段回退默认值并钳制到合法范围。
 * @param object settings 子对象。
 * @return 还原后的设置，等价于对原始值调用 clampLaunchPadSettings()。
 * @note 旧配置里残留的 `rows` / `columns` 键不读、不报错：启动台是单页流式布局，
 *       列数由放置区域自动算，写盘时也不会再写出这两个键。
 */
LaunchPadSettings settingsFromJson(const QJsonObject& object)
{
    LaunchPadSettings settings;
    settings.iconSize = rawInt(object, keyIconSize(), settings.iconSize);
    settings.cellSizePercent = rawInt(object, keyCellSizePercent(), settings.cellSizePercent);
    settings.areaPercent = rawInt(object, keyAreaPercent(), settings.areaPercent);
    settings.showNames = object.value(keyShowNames()).toBool(settings.showNames);
    settings.backgroundPath = object.value(keyBackgroundPath()).toString();
    settings.backgroundBlur = rawInt(object, keyBackgroundBlur(), settings.backgroundBlur);
    settings.backgroundOpacity = rawInt(object, keyBackgroundOpacity(), settings.backgroundOpacity);
    return clampLaunchPadSettings(settings);
}

/**
 * @brief 把设置序列化为 JSON 对象。
 * @param settings 待序列化设置。
 * @return settings 子对象。
 * @note 已废弃的 rows / columns 键不再写出：启动台是单页流式布局，行列由窗口自动算。
 */
QJsonObject settingsToJson(const LaunchPadSettings& settings)
{
    QJsonObject object;
    object.insert(keyIconSize(), settings.iconSize);
    object.insert(keyCellSizePercent(), settings.cellSizePercent);
    object.insert(keyAreaPercent(), settings.areaPercent);
    object.insert(keyShowNames(), settings.showNames);
    object.insert(keyBackgroundPath(), settings.backgroundPath);
    object.insert(keyBackgroundBlur(), settings.backgroundBlur);
    object.insert(keyBackgroundOpacity(), settings.backgroundOpacity);
    return object;
}

/**
 * @brief 从 JSON 还原启动计数，跳过非数值与空 id。
 * @param object launchCounts 子对象。
 * @return id → 启动次数，负数按 0 处理。
 */
QHash<QString, qint32> launchCountsFromJson(const QJsonObject& object)
{
    QHash<QString, qint32> counts;
    counts.reserve(object.size());
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
    {
        if (it.key().isEmpty() || !it.value().isDouble())
        {
            continue;
        }
        const qreal raw = it.value().toDouble();
        if (!qIsFinite(raw) || raw <= 0)
        {
            // 0 与负数没有意义（负数会让「常用优先」把条目排到最后），直接丢弃
            continue;
        }
        counts.insert(it.key(), static_cast<qint32>(qBound<qreal>(1, raw, kMaxLaunchCount)));
    }
    return counts;
}

/**
 * @brief 把启动计数序列化为 JSON 对象。
 * @param counts id → 启动次数。
 * @return launchCounts 子对象。
 */
QJsonObject launchCountsToJson(const QHash<QString, qint32>& counts)
{
    QJsonObject object;
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it)
    {
        object.insert(it.key(), it.value());
    }
    return object;
}

/**
 * @brief 按「启动次数降序、名称不区分大小写升序」比较两个条目。
 * @param left 左条目。
 * @param leftCount 左条目的启动次数。
 * @param right 右条目。
 * @param rightCount 右条目的启动次数。
 * @return left 排在 right 之前返回 true。
 * @note 名称完全相同时再按 target 比较，保证排序是全序、结果稳定。
 */
bool lessByPopularity(const LaunchEntry& left, qint32 leftCount, const LaunchEntry& right,
                      qint32 rightCount)
{
    if (leftCount != rightCount)
    {
        return leftCount > rightCount;
    }
    const qint32 byName = QString::compare(left.name, right.name, Qt::CaseInsensitive);
    if (byName != 0)
    {
        return byName < 0;
    }
    const qint32 byNameExact = QString::compare(left.name, right.name);
    if (byNameExact != 0)
    {
        return byNameExact < 0;
    }
    return QString::compare(left.target, right.target, Qt::CaseInsensitive) < 0;
}

/**
 * @brief 原地排序索引条目。
 * @param entries 待排序列表。
 * @param counts id → 启动次数。
 */
void sortEntries(QList<LaunchEntry>& entries, const QHash<QString, qint32>& counts)
{
    std::sort(entries.begin(), entries.end(),
              [&counts](const LaunchEntry& left, const LaunchEntry& right)
              {
                  return lessByPopularity(left, counts.value(left.id, 0), right,
                                          counts.value(right.id, 0));
              });
}

/**
 * @brief 把文本切成小写字母数字词。
 * @param text 待切分文本。
 * @return 按非字母数字分隔、逐词小写的列表；汉字连写算一个词。
 */
QStringList splitWords(const QString& text)
{
    QStringList words;
    QString current;
    current.reserve(text.size());
    for (const QChar ch : text)
    {
        if (ch.isLetterOrNumber())
        {
            current.append(ch.toLower());
            continue;
        }
        if (!current.isEmpty())
        {
            words.append(current);
            current.clear();
        }
    }
    if (!current.isEmpty())
    {
        words.append(current);
    }
    return words;
}

/**
 * @brief 取名称里各词的首字母（只取 ASCII 字母）。
 * @param name 条目显示名。
 * @return 小写首字母串，例如 "Visual Studio Code" → "vsc"。
 * @note 词边界包括标点、空白，以及「小写字母后跟大写字母」的驼峰边界。
 */
QString latinInitials(const QString& name)
{
    QString initials;
    bool atBoundary = true;
    bool previousLower = false;
    for (const QChar ch : name)
    {
        const bool asciiAlnum = ch.isLetterOrNumber() && ch.unicode() < 0x80;
        if (!asciiAlnum)
        {
            atBoundary = true;
            previousLower = false;
            continue;
        }
        if (atBoundary || (ch.isUpper() && previousLower))
        {
            initials.append(ch.toLower());
        }
        previousLower = ch.isLower();
        atBoundary = false;
    }
    return initials;
}

/**
 * @brief 去掉空白与标点并转小写，得到用于首字母匹配的紧凑关键词。
 * @param text 原始关键词。
 * @return 只含字母数字的小写串。
 */
QString compactKeyword(const QString& text)
{
    QString compact;
    compact.reserve(text.size());
    for (const QChar ch : text)
    {
        if (ch.isLetterOrNumber())
        {
            compact.append(ch.toLower());
        }
    }
    return compact;
}

/**
 * @brief 递归判断关键词各词能否依次命中名称里的一段词或一段词的首字母串。
 * @param queryWords 关键词按空白切分后的词列表。
 * @param queryIndex 当前处理的关键词下标。
 * @param nameWords 名称按非字母数字切分后的词列表。
 * @param nameIndex 当前可用的名称词起点。
 * @return 剩余关键词都能命中返回 true。
 * @note 每个关键词有两种命中方式，且允许跳过前面的名称词：
 *       - 是某个名称词的前缀（"code" ← Code）；
 *       - 是若干个连续名称词的首字母串（"vs" ← Visual Studio）。
 *       名称词数量很少（一般不超过 10 个），这里的回溯代价可以忽略。
 */
bool matchWordsAt(const QStringList& queryWords, qsizetype queryIndex, const QStringList& nameWords,
                  qsizetype nameIndex)
{
    if (queryIndex >= queryWords.size())
    {
        return true;
    }
    const QString& queryWord = queryWords.at(queryIndex);
    for (qsizetype start = nameIndex; start < nameWords.size(); ++start)
    {
        const QString& candidate = nameWords.at(start);
        if (candidate.isEmpty())
        {
            continue;
        }
        if (candidate.startsWith(queryWord) &&
            matchWordsAt(queryWords, queryIndex + 1, nameWords, start + 1))
        {
            return true;
        }
        // 关键词也可以是若干连续名称词的首字母串（"vs" ← Visual Studio）。
        // 这里直接比字符，不拼串：过滤路径每按键都要跑，避免 O(词数²) 次分配。
        for (qsizetype end = start; end < nameWords.size(); ++end)
        {
            const qsizetype span = end - start + 1;
            if (span > queryWord.size())
            {
                break;
            }
            const QString& word = nameWords.at(end);
            if (word.isEmpty() || word.at(0) != queryWord.at(span - 1))
            {
                break;
            }
            if (span == queryWord.size() &&
                matchWordsAt(queryWords, queryIndex + 1, nameWords, end + 1))
            {
                return true;
            }
        }
    }
    return false;
}

/**
 * @brief 判断关键词各词能否按顺序命中名称。
 * @param queryWords 关键词按空白切分后的词列表。
 * @param nameWords 名称按非字母数字切分后的词列表。
 * @return 全部关键词都能命中返回 true。
 * @note 用于 "vs code" 命中 "Visual Studio Code"：先由 "vs" 吃掉 Visual + Studio
 *       的首字母，再由 "code" 命中第三段词。
 */
bool matchesWordPrefixes(const QStringList& queryWords, const QStringList& nameWords)
{
    if (queryWords.isEmpty() || nameWords.isEmpty())
    {
        return false;
    }
    return matchWordsAt(queryWords, 0, nameWords, 0);
}
}  // namespace

LaunchPadSettings clampLaunchPadSettings(const LaunchPadSettings& settings)
{
    LaunchPadSettings clamped = settings;
    clamped.iconSize = qBound<qint32>(kMinIconSize, clamped.iconSize, kMaxIconSize);
    clamped.cellSizePercent =
        qBound<qint32>(kMinCellSizePercent, clamped.cellSizePercent, kMaxCellSizePercent);
    clamped.areaPercent = qBound<qint32>(kMinAreaPercent, clamped.areaPercent, kMaxAreaPercent);
    clamped.backgroundBlur =
        qBound<qint32>(kMinBackgroundBlur, clamped.backgroundBlur, kMaxBackgroundBlur);
    clamped.backgroundOpacity =
        qBound<qint32>(kMinBackgroundOpacity, clamped.backgroundOpacity, kMaxBackgroundOpacity);
    return clamped;
}

LaunchPadModel::LaunchPadModel(QString filePath) : m_filePath(std::move(filePath))
{
}

bool LaunchPadModel::load(QString* error)
{
    setError(error, QString());
    const QFileInfo info(m_filePath);
    if (!info.exists())
    {
        // 首次运行：沿用契约头里的默认值，计数为空，不算失败
        m_settings = LaunchPadSettings();
        m_launchCounts.clear();
        return true;
    }

    QFile file(m_filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        setError(
            error,
            QStringLiteral("无法打开启动台配置：%1").arg(QDir::toNativeSeparators(m_filePath)));
        return false;
    }

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError)
    {
        setError(error, QStringLiteral("启动台配置解析失败：%1（偏移 %2）")
                            .arg(parseError.errorString())
                            .arg(parseError.offset));
        return false;
    }
    if (!document.isObject())
    {
        setError(error, QStringLiteral("启动台配置根节点不是 JSON 对象：%1")
                            .arg(QDir::toNativeSeparators(m_filePath)));
        return false;
    }

    const QJsonObject root = document.object();
    // 版本只用于提示：更高版本新增的字段按未知字段忽略，已知字段照常读取
    const qint32 version = rawInt(root, keyVersion(), kConfigVersion);
    if (version > kConfigVersion)
    {
        qCInfo(lcLauncher)
            << "launchpad config version is newer than this build, ignoring unknown fields: version"
            << version;
    }

    // 先在局部变量里解析完再提交，解析失败时保留内存中的旧值
    const LaunchPadSettings loadedSettings = settingsFromJson(root.value(keySettings()).toObject());
    QHash<QString, qint32> loadedCounts =
        launchCountsFromJson(root.value(keyLaunchCounts()).toObject());
    m_settings = loadedSettings;
    m_launchCounts = std::move(loadedCounts);
    // 启动计数变化会影响「常用优先」顺序，重排一次索引，保持 entries() 的顺序不变量
    sortEntries(m_entries, m_launchCounts);
    return true;
}

bool LaunchPadModel::save(QString* error) const
{
    setError(error, QString());
    const QFileInfo info(m_filePath);
    if (!info.dir().exists() && !QDir().mkpath(info.absolutePath()))
    {
        setError(error, QStringLiteral("无法创建启动台配置目录：%1")
                            .arg(QDir::toNativeSeparators(info.absolutePath())));
        return false;
    }

    QJsonObject root;
    root.insert(keyVersion(), kConfigVersion);
    // 落盘前过一遍钳制：即使调用方绕过 setSettings() 直接改了非法值，也不会写出越界数据
    root.insert(keySettings(), settingsToJson(clampLaunchPadSettings(m_settings)));
    root.insert(keyLaunchCounts(), launchCountsToJson(m_launchCounts));

    // QSaveFile：写临时文件后原子替换，断电或崩溃不会留下半个 JSON
    QSaveFile file(m_filePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        setError(
            error,
            QStringLiteral("无法写入启动台配置：%1").arg(QDir::toNativeSeparators(m_filePath)));
        return false;
    }
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    const qint64 written = file.write(payload);
    if (written != payload.size())
    {
        // 写入不完整时取消临时文件，避免 QSaveFile 把半截 JSON 提交上去
        file.cancelWriting();
        setError(error, QStringLiteral("启动台配置写入不完整：%1（%2 / %3 字节）")
                            .arg(QDir::toNativeSeparators(m_filePath))
                            .arg(written)
                            .arg(payload.size()));
        return false;
    }
    if (!file.commit())
    {
        setError(
            error,
            QStringLiteral("启动台配置提交失败：%1").arg(QDir::toNativeSeparators(m_filePath)));
        return false;
    }
    return true;
}

QString LaunchPadModel::defaultFilePath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return QDir(dir).absoluteFilePath(QString::fromLatin1(kConfigFileName));
}

void LaunchPadModel::setShortcutResolver(std::function<QString(const QString&)> resolver)
{
    m_shortcutResolver = std::move(resolver);
}

void LaunchPadModel::setIndexFilteringEnabled(bool enabled)
{
    m_indexFilteringEnabled = enabled;
}

bool LaunchPadModel::rebuildIndex(QString* error)
{
    setError(error, QString());

    QStringList programRoots = m_scanRoots.programs;
    QStringList desktopRoots = m_scanRoots.desktops;
    QStringList pathDirs = m_scanRoots.pathDirs;
    if (!m_scanRoots.injected)
    {
        programRoots = defaultProgramRoots();
        desktopRoots = defaultDesktopRoots();
        pathDirs = defaultPathDirs();
    }

    m_entries.clear();
    m_nameKeyCache.clear();

    QSet<QString> seenTargets;
    for (const QString& root : programRoots)
    {
        scanProgramsRoot(root, m_entries, seenTargets, m_shortcutResolver, m_indexFilteringEnabled);
    }
    for (const QString& root : desktopRoots)
    {
        scanDesktopRoot(root, m_entries, seenTargets, m_shortcutResolver, m_indexFilteringEnabled);
    }
    scanPathDirs(pathDirs, m_entries, seenTargets, m_shortcutResolver, m_indexFilteringEnabled);

    sortEntries(m_entries, m_launchCounts);
    qCInfo(lcLauncher) << "launchpad index built, entries" << m_entries.size();
    return true;
}

void LaunchPadModel::setSettings(const LaunchPadSettings& settings)
{
    // 与 settingsFromJson() 走同一套边界：内存里的值与落盘后读回的值必须一致
    m_settings = clampLaunchPadSettings(settings);
}

QList<LaunchEntry> LaunchPadModel::entries() const
{
    return m_entries;
}

LaunchPadModel::MatchRank LaunchPadModel::rankOf(const QString& name, const QueryKeys& query,
                                                 const NameKeys& keys) const
{
    if (name.compare(query.keyword, Qt::CaseInsensitive) == 0)
    {
        return MatchRank::Exact;
    }
    if (name.startsWith(query.keyword, Qt::CaseInsensitive))
    {
        return MatchRank::Prefix;
    }
    if (!query.compact.isEmpty())
    {
        if (keys.latinInitials.startsWith(query.compact))
        {
            return MatchRank::Abbreviation;
        }
        // 主读音与多音字第二读音都参与判定：「音乐」既能被 yl 也能被 yy 命中
        if (!keys.pinyinInitials.isEmpty() && keys.pinyinInitials.startsWith(query.compact))
        {
            return MatchRank::Abbreviation;
        }
        if (!keys.pinyinAlternate.isEmpty() && keys.pinyinAlternate.startsWith(query.compact))
        {
            return MatchRank::Abbreviation;
        }
        if (!query.words.isEmpty() && matchesWordPrefixes(query.words, keys.words))
        {
            return MatchRank::Abbreviation;
        }
        if (!keys.pinyinInitials.isEmpty() && keys.pinyinInitials.contains(query.compact))
        {
            return MatchRank::Substring;
        }
        if (!keys.pinyinAlternate.isEmpty() && keys.pinyinAlternate.contains(query.compact))
        {
            return MatchRank::Substring;
        }
    }
    if (name.contains(query.keyword, Qt::CaseInsensitive))
    {
        return MatchRank::Substring;
    }
    return MatchRank::None;
}

QList<LaunchEntry> LaunchPadModel::filter(const QString& query) const
{
    const QString keyword = query.trimmed();
    if (keyword.isEmpty())
    {
        // 空关键词返回全部条目，顺序与 entries() 一致
        return m_entries;
    }

    QueryKeys queryKeys;
    queryKeys.keyword = keyword;
    queryKeys.compact = compactKeyword(keyword);
    queryKeys.words = splitWords(keyword);

    /// 候选条目：过滤后还要按等级与启动次数排序，先记下标避免复制条目。
    struct Candidate
    {
        MatchRank rank;
        qsizetype index;
    };

    QList<Candidate> candidates;
    candidates.reserve(m_entries.size());
    for (qsizetype index = 0; index < m_entries.size(); ++index)
    {
        const LaunchEntry& entry = m_entries.at(index);
        const MatchRank rank = rankOf(entry.name, queryKeys, nameKeysFor(entry.name));
        if (rank != MatchRank::None)
        {
            candidates.append(Candidate{rank, index});
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [this](const Candidate& left, const Candidate& right)
              {
                  if (left.rank != right.rank)
                  {
                      return left.rank < right.rank;
                  }
                  // 同档按「启动次数降序、名称升序」，与索引排序规则保持一致
                  const LaunchEntry& leftEntry = m_entries.at(left.index);
                  const LaunchEntry& rightEntry = m_entries.at(right.index);
                  return lessByPopularity(leftEntry, m_launchCounts.value(leftEntry.id, 0),
                                          rightEntry, m_launchCounts.value(rightEntry.id, 0));
              });

    QList<LaunchEntry> result;
    result.reserve(candidates.size());
    for (const Candidate& candidate : candidates)
    {
        result.append(m_entries.at(candidate.index));
    }
    return result;
}

const LaunchPadSettings& LaunchPadModel::settings() const
{
    return m_settings;
}

void LaunchPadModel::recordLaunch(const QString& id)
{
    if (id.isEmpty())
    {
        return;
    }
    const qint32 current = m_launchCounts.value(id, 0);
    // 计数上限钳制：长期使用后不能溢出成负数，否则「常用优先」会把条目排到最后
    const qint32 next = current >= kMaxLaunchCount ? kMaxLaunchCount : current + 1;
    m_launchCounts.insert(id, next);
    // 启动次数变化会影响索引顺序，原地重排，让 entries() 也立刻反映新顺序
    sortEntries(m_entries, m_launchCounts);
}

#if defined(MYDOCK_TESTING)
void LaunchPadModel::setScanRootsForTesting(const QStringList& programRoots,
                                            const QStringList& desktopRoots,
                                            const QStringList& pathDirs)
{
    m_scanRoots.programs = programRoots;
    m_scanRoots.desktops = desktopRoots;
    m_scanRoots.pathDirs = pathDirs;
    m_scanRoots.injected = true;
}

void LaunchPadModel::setEntriesForTesting(const QList<LaunchEntry>& entries)
{
    replaceEntries(entries);
}
#endif  // MYDOCK_TESTING

void LaunchPadModel::replaceEntries(const QList<LaunchEntry>& entries)
{
    m_entries = entries;
    m_nameKeyCache.clear();
    sortEntries(m_entries, m_launchCounts);
}

void LaunchPadModel::mergeLaunchCountsFrom(const LaunchPadModel& other)
{
    bool changed = false;
    for (auto it = other.m_launchCounts.constBegin(); it != other.m_launchCounts.constEnd(); ++it)
    {
        const qint32 current = m_launchCounts.value(it.key(), 0);
        if (it.value() > current)
        {
            m_launchCounts.insert(it.key(), it.value());
            changed = true;
        }
    }
    if (!changed)
    {
        return;
    }
    // 计数变了会影响「常用优先」排序：条目集合不变，只需按新计数重排
    sortEntries(m_entries, m_launchCounts);
}

LaunchPadModel::NameKeys LaunchPadModel::nameKeysFor(const QString& name) const
{
    // 以名称为键：缓存内容完全由名称决定，因此不依赖条目 id 的非空与唯一性
    const auto it = m_nameKeyCache.constFind(name);
    if (it != m_nameKeyCache.constEnd())
    {
        return it.value();
    }
    NameKeys keys;
    keys.latinInitials = latinInitials(name);
    keys.pinyinInitials = pinyinInitialsOf(name);
    keys.pinyinAlternate = pinyinAlternateInitialsOf(name);
    keys.words = splitWords(name);
    m_nameKeyCache.insert(name, keys);
    return keys;
}

#if defined(MYDOCK_TESTING)
qint32 LaunchPadModel::launchCount(const QString& id) const
{
    return m_launchCounts.value(id, 0);
}
#endif  // MYDOCK_TESTING
}  // namespace my_dock::launcher
