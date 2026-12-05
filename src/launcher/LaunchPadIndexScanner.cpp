/**
 * @file   LaunchPadIndexScanner.cpp
 * @brief  索引扫描实现：开始菜单递归、桌面 / PATH 当前层、去重与系统默认根目录。
 */
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <utility>

#include "core/PathText.hpp"
#include "launcher/LaunchPadIndexScanner.hpp"
#include "launcher/LaunchPadLogging.hpp"

namespace my_dock::launcher
{
namespace
{
/// 条目 id 取 SHA-1 十六进制串的前若干位：16 位十六进制即 64 bit，碰撞概率可忽略。
constexpr qsizetype kIdHexLength = 16;
/// PATH 扫描收录上限：系统 PATH 很长，不设上限会让索引爆炸到上万条。
constexpr qsizetype kMaxPathEntries = 500;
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
        qCInfo(lcLauncher) << "start menu directory missing, skipped:" << core::toUserPath(root);
        return;
    }
    if (!rootInfo.isReadable())
    {
        qCWarning(lcLauncher) << "start menu directory unreadable, skipped:"
                              << core::toUserPath(root);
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
        qCInfo(lcLauncher) << "desktop directory missing, skipped:" << core::toUserPath(root);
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
            qCDebug(lcLauncher) << "PATH directory missing, skipped:" << core::toUserPath(root);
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

}  // namespace

LaunchPadIndexScanner::Roots LaunchPadIndexScanner::defaultRoots()
{
    Roots roots;
    roots.programs = defaultProgramRoots();
    roots.desktops = defaultDesktopRoots();
    roots.pathDirs = defaultPathDirs();
    return roots;
}

QList<LaunchEntry> LaunchPadIndexScanner::scan(const Roots& roots, const Options& options)
{
    QList<LaunchEntry> entries;
    QSet<QString> seenTargets;
    for (const QString& root : roots.programs)
    {
        scanProgramsRoot(root, entries, seenTargets, options.shortcutResolver,
                         options.filterUserApps);
    }
    for (const QString& root : roots.desktops)
    {
        scanDesktopRoot(root, entries, seenTargets, options.shortcutResolver,
                        options.filterUserApps);
    }
    scanPathDirs(roots.pathDirs, entries, seenTargets, options.shortcutResolver,
                 options.filterUserApps);
    return entries;
}
}  // namespace my_dock::launcher