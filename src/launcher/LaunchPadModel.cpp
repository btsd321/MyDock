/**
 * @file   LaunchPadModel.cpp
 * @brief  启动台数据层实现：索引扫描、关键词过滤、排名与外观设置归一化。
 *
 * @details
 * 职责分四段：
 * - 索引：扫描开始菜单（递归）、桌面（单层）与 PATH（单层 *.exe），
 *   生成 LaunchEntry 并按「启动次数降序、名称升序」排序。
 * - 过滤：按「完全匹配 > 前缀 > 首字母缩写/拼音 > 子串」四档打分，
 *   同档再按启动次数与名称排序，保证结果稳定可测。
 * - 排名：过滤结果按四档相关性排序，同档再按启动次数与名称，保证顺序稳定可测。
 * - 设置归一化：钳制图标 / 网格 / 背景数值，校验背景来源枚举与纯色 `#rrggbb`。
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
#include <QLoggingCategory>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>
#include <QtGlobal>
#include <algorithm>
#include <limits>
#include <utility>

#include "core/ErrorReport.hpp"
#include "core/PathText.hpp"
#include "launcher/LaunchPadIndexScanner.hpp"
#include "launcher/LaunchPadLogging.hpp"
#include "launcher/LaunchPadModel.hpp"
#include "launcher/LaunchPadQueryMatcher.hpp"
#include "launcher/PinyinTable.hpp"

Q_LOGGING_CATEGORY(lcLauncher, "mydock.launcher")

namespace my_dock::launcher
{
using my_dock::core::setError;

namespace
{
/// 启动计数上限：达到 int32 上限后不再自增，避免溢出成负数把常用条目排到最后。
constexpr qint32 kMaxLaunchCount = std::numeric_limits<qint32>::max();
// 模糊强度、图标尺寸、槽位倍率、放置区域与不透明度的钳制上下限全部来自契约头
// （LaunchPadModel.hpp 的 kMin* / kMax* 常量）：这里与 LaunchPadItemsStore 共用同一份口径，
// 不在本文件另写一遍。

/// 只保留可执行文件，并过滤卸载入口与 Windows 自带组件/系统工具。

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
                  return LaunchPadQueryMatcher::lessByPopularity(left, counts.value(left.id, 0),
                                                                 right, counts.value(right.id, 0));
              });
}

}  // namespace

/**
 * @brief 纯色背景的默认颜色。
 * @return 小写 `#12141a`。
 */
QString defaultBackgroundColor()
{
    return QStringLiteral("#12141a");
}

/**
 * @brief 把颜色文本规范化为小写 `#rrggbb`。
 * @param color 用户输入或配置里的颜色文本，允许带一个前导 `#`。
 * @return 合法时返回小写 `#rrggbb`；长度或字符不合法时返回空串。
 * @note 逐字符校验而不是正则：这里只接受 ASCII 的 0-9a-f，`QChar::digitValue()` 会
 *       把非 ASCII 数字也算进去；正则则每次调用都要构造匹配器。
 */
QString normalizeBackgroundColor(const QString& color)
{
    QString text = color.trimmed();
    if (text.startsWith(QLatin1Char('#')))
    {
        text.remove(0, 1);
    }
    if (text.size() != 6)
    {
        return {};
    }
    QString normalized;
    normalized.reserve(7);
    normalized += QLatin1Char('#');
    for (const QChar character : text)
    {
        const ushort code = character.unicode();
        if (code >= static_cast<ushort>('0') && code <= static_cast<ushort>('9'))
        {
            normalized += QLatin1Char(static_cast<char>(code));
        }
        else if (code >= static_cast<ushort>('a') && code <= static_cast<ushort>('f'))
        {
            normalized += QLatin1Char(static_cast<char>(code));
        }
        else if (code >= static_cast<ushort>('A') && code <= static_cast<ushort>('F'))
        {
            normalized += QLatin1Char(
                static_cast<char>(code - static_cast<ushort>('A') + static_cast<ushort>('a')));
        }
        else
        {
            return {};
        }
    }
    return normalized;
}

/**
 * @brief 背景来源转 JSON 字符串。
 * @param source 背景来源。
 * @return `system` / `solid` / `wallpaperEngine` / `image`；越界枚举按 `system`。
 */
QString backgroundSourceToString(LaunchPadBackgroundSource source)
{
    switch (source)
    {
        case LaunchPadBackgroundSource::SystemWallpaper:
            return QStringLiteral("system");
        case LaunchPadBackgroundSource::SolidColor:
            return QStringLiteral("solid");
        case LaunchPadBackgroundSource::WallpaperEngine:
            return QStringLiteral("wallpaperEngine");
        case LaunchPadBackgroundSource::CustomImage:
            return QStringLiteral("image");
    }
    return QStringLiteral("system");
}

/**
 * @brief 把 JSON 字符串转成背景来源。
 * @param text JSON 里的字符串值。
 * @return 合法时返回来源；未知值返回 `std::nullopt`。
 */
std::optional<LaunchPadBackgroundSource> parseBackgroundSource(const QString& text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.compare(QStringLiteral("system"), Qt::CaseInsensitive) == 0)
    {
        return LaunchPadBackgroundSource::SystemWallpaper;
    }
    if (trimmed.compare(QStringLiteral("solid"), Qt::CaseInsensitive) == 0)
    {
        return LaunchPadBackgroundSource::SolidColor;
    }
    if (trimmed.compare(QStringLiteral("wallpaperEngine"), Qt::CaseInsensitive) == 0)
    {
        return LaunchPadBackgroundSource::WallpaperEngine;
    }
    if (trimmed.compare(QStringLiteral("image"), Qt::CaseInsensitive) == 0)
    {
        return LaunchPadBackgroundSource::CustomImage;
    }
    return std::nullopt;
}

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
    clamped.backgroundAudioVolume = qBound<qint32>(
        kMinBackgroundAudioVolume, clamped.backgroundAudioVolume, kMaxBackgroundAudioVolume);

    // 颜色只认 #RRGGBB：非法值退回默认色，避免绘制层拿到无法解析的字符串。
    const QString normalizedColor = normalizeBackgroundColor(clamped.backgroundColor);
    clamped.backgroundColor =
        normalizedColor.isEmpty() ? defaultBackgroundColor() : normalizedColor;

    // 枚举值可能是配置里强转出来的越界整数：越界按默认来源处理。
    const auto sourceValue = static_cast<qint32>(clamped.backgroundSource);
    if (sourceValue < static_cast<qint32>(LaunchPadBackgroundSource::SystemWallpaper) ||
        sourceValue > static_cast<qint32>(LaunchPadBackgroundSource::CustomImage))
    {
        clamped.backgroundSource = LaunchPadBackgroundSource::SystemWallpaper;
    }
    // 指定图片允许暂时为空路径：用户可能刚点「图片」还没挑文件，解析层会回退到
    // Wallpaper Engine / 系统壁纸，不在数据层把用户刚选的来源改掉。
    return clamped;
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

    LaunchPadIndexScanner::Roots roots;
    roots.injected = m_scanRoots.injected;
    if (m_scanRoots.injected)
    {
        roots.programs = m_scanRoots.programs;
        roots.desktops = m_scanRoots.desktops;
        roots.pathDirs = m_scanRoots.pathDirs;
    }
    else
    {
        roots = LaunchPadIndexScanner::defaultRoots();
    }

    LaunchPadIndexScanner::Options options;
    options.shortcutResolver = m_shortcutResolver;
    options.filterUserApps = m_indexFilteringEnabled;

    m_entries = LaunchPadIndexScanner::scan(roots, options);
    m_matcher.clearCache();
    sortEntriesByPopularity();
    qCInfo(lcLauncher) << "launchpad index built, entries" << m_entries.size();
    return true;
}

void LaunchPadModel::setSettings(const LaunchPadSettings& settings)
{
    // 与落盘路径共用同一套边界常量：内存里的值也必须落在合法范围内
    m_settings = clampLaunchPadSettings(settings);
}

QList<LaunchEntry> LaunchPadModel::entries() const
{
    return m_entries;
}

QList<LaunchEntry> LaunchPadModel::filter(const QString& query) const
{
    return m_matcher.filter(m_entries, query, m_launchCounts);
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
    sortEntriesByPopularity();
}

void LaunchPadModel::sortEntriesByPopularity()
{
    sortEntries(m_entries, m_launchCounts);
}

}  // namespace my_dock::launcher
