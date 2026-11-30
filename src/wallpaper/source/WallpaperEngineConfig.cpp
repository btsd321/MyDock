/**
 * @file   WallpaperEngineConfig.cpp
 * @brief  Wallpaper Engine `config.json` 的选中壁纸解析。
 *
 * @details
 * 解析顺序：限长 → `QJsonDocument` 解析 → 按用户名挑一份用户段 → 逐个 `MonitorN` 取 `file`。
 * 用户段的挑选规则：
 * 1. 与 `preferredUser` 完全相同的键优先，其次是忽略大小写相同的键（Windows 用户名不区分大小写）；
 * 2. 优先用户没有可用选中项时，按键序取第一份有可用选中项的用户段。
 *
 * @note
 * - `QJsonObject` 按键名排序存储，「第一份」指键名字典序的第一份，不是文件里的书写顺序。
 * - 任何一层类型不符（不是对象 / `file` 不是字符串）都按「该项不存在」处理，不让整份文件失败。
 * - 只依赖 QtCore；`FormatLimits.hpp` 只提供 constexpr 常量，不需要链接 format 模块。
 */
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QStringList>
#include <QStringView>
#include <algorithm>
#include <utility>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/source/WallpaperEngineConfig.hpp"

namespace my_dock::wallpaper::source
{
namespace
{
/// 显示器键的固定前缀。
constexpr QStringView kMonitorPrefix = u"Monitor";

/// 显示器序号最多位数：9 位十进制一定装得进 qint32，避免 toInt 溢出判断。
constexpr qsizetype kMaxMonitorDigits = 9;

/**
 * @brief 带序号的选中项，用于按数字序排序。
 */
struct NumberedSelection
{
    qint32 number{0};             ///< `MonitorN` 的 N
    SelectedWallpaper selection;  ///< 选中项
};

/**
 * @brief 写失败原因（指针为空时什么也不做）。
 * @param error 输出位置，可为 nullptr。
 * @param message 失败原因。
 */
void writeError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 取对象里的子对象。
 * @param value 父节点。
 * @param key 子键。
 * @return 父节点是对象且子节点也是对象时返回子对象，否则返回空对象。
 */
QJsonObject childObject(const QJsonValue& value, const QString& key)
{
    if (!value.isObject())
    {
        return {};
    }
    const QJsonValue child = value.toObject().value(key);
    return child.isObject() ? child.toObject() : QJsonObject{};
}

/**
 * @brief 把 `MonitorN` 解析成 N。
 * @param key 显示器键。
 * @return 序号；不是 `Monitor` + 十进制数（不允许前导零）时返回 -1。
 */
qint32 monitorNumber(const QString& key)
{
    if (!key.startsWith(kMonitorPrefix))
    {
        return -1;
    }
    const QStringView digits = QStringView(key).mid(kMonitorPrefix.size());
    if (digits.isEmpty() || digits.size() > kMaxMonitorDigits)
    {
        return -1;
    }
    // 只认 ASCII 数字：QChar::isDigit 会放过全角等其他数字字符
    for (const QChar ch : digits)
    {
        if (ch.unicode() < u'0' || ch.unicode() > u'9')
        {
            return -1;
        }
    }
    // 前导零（Monitor01）与 Monitor1 会被当成同一个显示器，直接拒绝
    if (digits.size() > 1 && digits.front() == u'0')
    {
        return -1;
    }
    bool ok = false;
    const qint32 number = digits.toInt(&ok);
    return ok ? number : -1;
}

/**
 * @brief 取选中项里的播放列表名。
 * @param playlist `playlist` 字段。
 * @return 对象形式取其 `name`，字符串形式原样返回；其余返回空串。
 */
QString playlistNameOf(const QJsonValue& playlist)
{
    if (playlist.isString())
    {
        return playlist.toString();
    }
    if (playlist.isObject())
    {
        const QJsonValue name = playlist.toObject().value(QStringLiteral("name"));
        if (name.isString())
        {
            return name.toString();
        }
    }
    return {};
}

/**
 * @brief 从一个用户段取出全部可用的选中项。
 * @param profile 用户段（`config.json` 顶层某个键的值）。
 * @return 按显示器序号排好的选中项；没有可用项时为空。
 */
QList<SelectedWallpaper> selectionsOfProfile(const QJsonValue& profile)
{
    const QJsonObject general = childObject(profile, QStringLiteral("general"));
    const QJsonObject wallpaperConfig = childObject(general, QStringLiteral("wallpaperconfig"));
    const QJsonObject selected = childObject(wallpaperConfig, QStringLiteral("selectedwallpapers"));

    QList<NumberedSelection> numbered;
    for (auto it = selected.constBegin(); it != selected.constEnd(); ++it)
    {
        const qint32 number = monitorNumber(it.key());
        if (number < 0 || !it.value().isObject())
        {
            continue;
        }
        const QJsonObject monitor = it.value().toObject();
        const QJsonValue file = monitor.value(QStringLiteral("file"));
        if (!file.isString() || file.toString().isEmpty())
        {
            continue;
        }
        NumberedSelection entry;
        entry.number = number;
        entry.selection.monitorKey = it.key();
        entry.selection.file = file.toString();
        entry.selection.playlistName = playlistNameOf(monitor.value(QStringLiteral("playlist")));
        numbered.append(entry);
    }

    // QJsonObject 的键是字典序（Monitor10 排在 Monitor2 前），这里改成数字序
    std::sort(numbered.begin(), numbered.end(),
              [](const NumberedSelection& left, const NumberedSelection& right)
              {
                  return left.number < right.number;
              });

    QList<SelectedWallpaper> result;
    result.reserve(numbered.size());
    for (const NumberedSelection& entry : std::as_const(numbered))
    {
        result.append(entry.selection);
    }
    return result;
}

/**
 * @brief 找与优先用户名对应的顶层键。
 * @param root `config.json` 根对象。
 * @param preferredUser 优先用户名。
 * @return 完全相同的键优先，其次忽略大小写相同的键；都没有返回空串。
 */
QString matchingUserKey(const QJsonObject& root, const QString& preferredUser)
{
    if (preferredUser.isEmpty())
    {
        return {};
    }
    if (root.contains(preferredUser))
    {
        return preferredUser;
    }
    const QStringList keys = root.keys();
    for (const QString& key : keys)
    {
        if (key.compare(preferredUser, Qt::CaseInsensitive) == 0)
        {
            return key;
        }
    }
    return {};
}
}  // namespace

QList<SelectedWallpaper> parseSelectedWallpapers(const QByteArray& json,
                                                 const QString& preferredUser, QString* error)
{
    if (json.size() > format::kMaxJsonDocumentBytes)
    {
        writeError(error, QStringLiteral("config.json 超过 %1 字节上限（实际 %2 字节）")
                              .arg(format::kMaxJsonDocumentBytes)
                              .arg(json.size()));
        return {};
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError)
    {
        writeError(error, QStringLiteral("config.json 不是有效的 JSON：%1（偏移 %2）")
                              .arg(parseError.errorString())
                              .arg(parseError.offset));
        return {};
    }
    if (!document.isObject())
    {
        writeError(error, QStringLiteral("config.json 的根节点不是对象"));
        return {};
    }
    const QJsonObject root = document.object();

    // 当前用户的那一份优先：换过 Windows 用户名后旧用户段仍会留在文件里
    const QString preferredKey = matchingUserKey(root, preferredUser);
    if (!preferredKey.isEmpty())
    {
        const QList<SelectedWallpaper> selections = selectionsOfProfile(root.value(preferredKey));
        if (!selections.isEmpty())
        {
            return selections;
        }
    }

    for (auto it = root.constBegin(); it != root.constEnd(); ++it)
    {
        if (it.key() == preferredKey)
        {
            continue;
        }
        const QList<SelectedWallpaper> selections = selectionsOfProfile(it.value());
        if (!selections.isEmpty())
        {
            return selections;
        }
    }

    writeError(error, QStringLiteral("config.json 里没有任何显示器的选中壁纸"));
    return {};
}

std::optional<SelectedWallpaper> selectionForMonitor(const QList<SelectedWallpaper>& selections,
                                                     qint32 monitorIndex)
{
    const QString wanted = kMonitorPrefix.toString() + QString::number(monitorIndex);
    const QString fallback = kMonitorPrefix.toString() + QString::number(0);
    std::optional<SelectedWallpaper> fallbackSelection;
    for (const SelectedWallpaper& selection : selections)
    {
        if (monitorIndex >= 0 && selection.monitorKey == wanted)
        {
            return selection;
        }
        if (!fallbackSelection && selection.monitorKey == fallback)
        {
            fallbackSelection = selection;
        }
    }
    return fallbackSelection;
}
}  // namespace my_dock::wallpaper::source
