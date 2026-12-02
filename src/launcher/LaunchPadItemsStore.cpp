/**
 * @file   LaunchPadItemsStore.cpp
 * @brief  用户条目配置文件读写的实现：JSON 校验、归一化与原子写。
 *
 * @details
 * 读写共用同一个归一化函数（normalizedItems），只有「是否丢弃 target 不可用的条目」
 * 一个开关不同：
 * - 加载：丢弃（启动台只该显示能启动的东西）；
 * - 写盘：保留（配置不该因为 U 盘没插就把用户条目删掉）。
 *
 * @note 版本号严格判定：`version` 不等于当前版本就拒绝读写，不尝试兼容解析。
 *       用户条目是唯一数据源，读到看不懂的版本还硬按旧结构解析，
 *       可能在下一次写盘时把新版本的数据结构抹掉。
 */
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QSet>
#include <QStandardPaths>
#include <QString>
#include <QUrl>
#include <QUuid>
#include <QtGlobal>
#include <algorithm>
#include <limits>
#include <optional>
#include <utility>

#include "core/ErrorReport.hpp"
#include "core/JsonFile.hpp"
#include "core/LaunchTarget.hpp"
#include "core/PathText.hpp"
#include "launcher/LaunchPadItemJson.hpp"
#include "launcher/LaunchPadItemsStore.hpp"

Q_LOGGING_CATEGORY(lcLaunchPadStore, "mydock.launcher.items.store")

namespace my_dock::launcher
{
using my_dock::core::setError;

namespace
{
/// 配置格式版本，字段结构变化时递增。
constexpr qint32 kConfigVersion = 1;
/// 条目 id 的长度（UUID 去掉大括号后的前 8 位十六进制）。
constexpr qsizetype kIdLength = 8;
/// 生成 id 时的重试上限：8 位十六进制的碰撞概率可忽略，重试只是防御性兜底。
constexpr qint32 kMaxIdAttempts = 8;
/// 配置文件名。
const char kConfigFileName[] = "launchpad-items.json";

// ---- 根节点键名：用函数返回 QStringLiteral，避免命名空间级 QString 常量 ----
QString keyVersion()
{
    return QStringLiteral("version");
}

QString keyItems()
{
    return QStringLiteral("items");
}

/**
 * @brief 设置段的键名。
 * @return JSON 键。
 */
QString keySettings()
{
    return QStringLiteral("settings");
}

/**
 * @brief 读取整型字段（前置声明，定义在本文件后面）。
 * @param object 源对象。
 * @param key 键名。
 * @param fallback 缺失或类型不对时的回退值。
 * @return 整型值。
 */
qint32 rawInt(const QJsonObject& object, const QString& key, qint32 fallback);

/**
 * @brief 把一份设置写成 JSON 对象。
 * @param settings 待写设置。
 * @return JSON 对象（字段名与结构体字段同名）。
 */
QJsonObject settingsToJson(const LaunchPadSettings& settings)
{
    QJsonObject object;
    object.insert(QStringLiteral("iconSize"), settings.iconSize);
    object.insert(QStringLiteral("cellSizePercent"), settings.cellSizePercent);
    object.insert(QStringLiteral("areaPercent"), settings.areaPercent);
    object.insert(QStringLiteral("showNames"), settings.showNames);
    object.insert(QStringLiteral("backgroundSource"),
                  backgroundSourceToString(settings.backgroundSource));
    object.insert(QStringLiteral("backgroundColor"), settings.backgroundColor);
    object.insert(QStringLiteral("backgroundPath"), settings.backgroundPath);
    object.insert(QStringLiteral("backgroundBlur"), settings.backgroundBlur);
    object.insert(QStringLiteral("backgroundOpacity"), settings.backgroundOpacity);
    object.insert(QStringLiteral("backgroundAudioEnabled"), settings.backgroundAudioEnabled);
    object.insert(QStringLiteral("backgroundAudioVolume"), settings.backgroundAudioVolume);
    return object;
}

/**
 * @brief 从根对象里读设置段，缺失或类型不对时逐字段回退默认值。
 * @param root 配置根对象。
 * @return 规范化后的设置（图标大小、槽位倍率、放置区域、模糊、不透明度、壁纸音量都夹到合法区间）。
 * @note 旧配置里残留的 `rows` / `columns` 键不读、不报错：启动台是单页流式布局，
 *       列数由放置区域自动算，写盘时也不会再写出这两个键。
 * @note 钳制范围与默认值来自 LaunchPadModel.hpp 的共享常量与 clampLaunchPadSettings()，
 *       与 LaunchPadModel::setSettings() 是同一份口径。
 */
LaunchPadSettings parseSettings(const QJsonObject& root)
{
    LaunchPadSettings settings;
    const QJsonValue value = root.value(keySettings());
    if (!value.isObject())
    {
        return settings;
    }
    const QJsonObject object = value.toObject();
    settings.iconSize = rawInt(object, QStringLiteral("iconSize"), settings.iconSize);
    settings.cellSizePercent =
        rawInt(object, QStringLiteral("cellSizePercent"), settings.cellSizePercent);
    settings.areaPercent = rawInt(object, QStringLiteral("areaPercent"), settings.areaPercent);
    settings.showNames = object.value(QStringLiteral("showNames")).toBool(settings.showNames);
    settings.backgroundPath =
        object.value(QStringLiteral("backgroundPath")).toString(settings.backgroundPath);
    settings.backgroundColor =
        object.value(QStringLiteral("backgroundColor")).toString(settings.backgroundColor);

    // 来源字段是后加的：缺失时按旧语义推断（有路径=指定图片，无路径=系统壁纸）。
    // 空路径迁移到系统壁纸是有意的新默认（不再自动跟随 WE，用户可在设置里显式选择）。
    // 字段存在但值不认识时也走同一条推断，避免把坏配置变成「永远纯色」。
    const QJsonValue sourceValue = object.value(QStringLiteral("backgroundSource"));
    const std::optional<LaunchPadBackgroundSource> parsedSource =
        sourceValue.isString() ? parseBackgroundSource(sourceValue.toString()) : std::nullopt;
    if (parsedSource.has_value())
    {
        settings.backgroundSource = *parsedSource;
    }
    else
    {
        settings.backgroundSource = settings.backgroundPath.trimmed().isEmpty()
                                        ? LaunchPadBackgroundSource::SystemWallpaper
                                        : LaunchPadBackgroundSource::CustomImage;
        if (sourceValue.isString())
        {
            qCWarning(lcLaunchPadStore)
                << "unknown launchpad background source, falling back:" << sourceValue.toString();
        }
    }

    settings.backgroundBlur =
        rawInt(object, QStringLiteral("backgroundBlur"), settings.backgroundBlur);
    settings.backgroundOpacity =
        rawInt(object, QStringLiteral("backgroundOpacity"), settings.backgroundOpacity);
    settings.backgroundAudioEnabled = object.value(QStringLiteral("backgroundAudioEnabled"))
                                          .toBool(settings.backgroundAudioEnabled);
    settings.backgroundAudioVolume =
        rawInt(object, QStringLiteral("backgroundAudioVolume"), settings.backgroundAudioVolume);
    return clampLaunchPadSettings(settings);
}
/**
 * @brief 读取 JSON 里的整数，类型不对或超出 qint32 范围时回退默认值。
 * @param object 配置对象。
 * @param key 键名。
 * @param fallback 字段缺失或类型错误时使用的默认值。
 * @return 读到的整数；越界输入按缺失处理，避免 double → qint32 的未定义行为。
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
        return fallback;
    }
    return static_cast<qint32>(raw);
}

/**
 * @brief 生成一个不与已收录 id 冲突的 8 位 UUID 片段。
 * @param seenIds 已收录的 id 集合。
 * @return 8 位十六进制小写串。
 */
QString freshItemId(QSet<QString>& seenIds)
{
    QString candidate;
    qint32 attempts = 0;
    do
    {
        candidate = QUuid::createUuid().toString(QUuid::WithoutBraces).left(kIdLength);
        ++attempts;
    } while (seenIds.contains(candidate) && attempts < kMaxIdAttempts);
    return candidate;
}

/**
 * @brief 由 target 派生显示名，用于 name 为空时的兜底。
 * @param target 已确认可用的启动目标。
 * @return `QFileInfo(target).completeBaseName()`；URL 取路径段，仍为空时退到 target。
 * @note 兜底必须非空：界面上出现「无名图标」比显示原始路径更难排查。
 */
QString fallbackName(const QString& target)
{
    // URL 用路径段参与文件名解析，例如 https://example.com/app.exe → app
    const core::LaunchTarget parsed = core::analyzeLaunchTarget(target);
    const QString path =
        parsed.kind == core::LaunchTargetKind::Url ? QUrl(parsed.text).path() : parsed.text;
    const QFileInfo info(path);
    const QString baseName = info.completeBaseName();
    if (!baseName.isEmpty())
    {
        return baseName;
    }
    const QString fileName = info.fileName();
    if (!fileName.isEmpty())
    {
        return fileName;
    }
    return target;
}

/**
 * @brief 归一化条目列表：字段收敛、id 补全、名称兜底、order 压实与条数上限。
 * @param items 待归一化条目（按配置文件 / 内存里的顺序）。
 * @param dropUnusableTargets 是否丢弃 target 不可用的条目：加载为 true，写盘为 false。
 * @return 归一化后的条目列表：`order` 是唯一的网格槽位（允许空洞）。
 */
QList<LaunchPadItem> normalizedItems(const QList<LaunchPadItem>& items, bool dropUnusableTargets)
{
    QList<LaunchPadItem> accepted;
    accepted.reserve(qMin(items.size(), kMaxLaunchPadItems));
    QSet<QString> seenIds;
    for (const LaunchPadItem& candidate : items)
    {
        LaunchPadItem item = candidate;
        item.id = item.id.trimmed();
        item.name = item.name.trimmed();
        item.target = item.target.trimmed();
        item.iconPath = item.iconPath.trimmed();
        // 只有 -1 表示「默认图标」，其余负数一律收敛成 -1，0 才是第一个图标
        item.iconIndex = item.iconIndex < 0 ? -1 : item.iconIndex;

        if (item.target.isEmpty())
        {
            qCWarning(lcLaunchPadStore) << "drop launchpad item without target:" << item.name;
            continue;
        }
        const core::LaunchTarget target = core::analyzeLaunchTarget(item.target);
        const bool urlTarget = target.kind == core::LaunchTargetKind::Url;
        const bool existingPath = core::launchTargetExists(target);
        if (!urlTarget && !existingPath)
        {
            if (dropUnusableTargets)
            {
                qCWarning(lcLaunchPadStore)
                    << "drop launchpad item with unusable target:" << item.target;
                continue;
            }
        }
        else if (!urlTarget)
        {
            // 绝对路径统一成 Qt 形式（`/` 分隔、去掉 ./ 与多余分隔符），与索引侧口径一致
            item.target = QDir::cleanPath(QFileInfo(item.target).absoluteFilePath());
        }

        if (item.name.isEmpty())
        {
            item.name = fallbackName(item.target);
            qCDebug(lcLaunchPadStore) << "launchpad item name filled from target:" << item.name;
        }
        if (item.id.isEmpty())
        {
            item.id = freshItemId(seenIds);
        }
        if (seenIds.contains(item.id))
        {
            // 重复 id 会让「按 id 删除 / 启动计数」指错条目，必须消歧
            const QString duplicate = item.id;
            item.id = freshItemId(seenIds);
            qCWarning(lcLaunchPadStore)
                << "duplicate launchpad item id regenerated:" << duplicate << "->" << item.id;
        }
        seenIds.insert(item.id);
        accepted.append(item);
    }

    // 按记录的 order 稳定排序（缺失 order 都算 0，保持文件里的相对顺序）。
    // order 是「网格槽位」：允许空洞（用户可以把图标放到任意格子），只保证唯一；
    // 空 / 负数 / 重复的槽位补最小空位。
    std::stable_sort(accepted.begin(), accepted.end(),
                     [](const LaunchPadItem& left, const LaunchPadItem& right)
                     {
                         return left.order < right.order;
                     });
    if (accepted.size() > kMaxLaunchPadItems)
    {
        qCWarning(lcLaunchPadStore) << "too many launchpad items, truncating to"
                                    << kMaxLaunchPadItems << "from" << accepted.size();
        accepted.resize(kMaxLaunchPadItems);
    }
    QSet<qint32> usedSlots;
    QList<qsizetype> needsSlot;
    for (qsizetype index = 0; index < accepted.size(); ++index)
    {
        // 手改配置可能写出很大的 order：限制在合理范围，避免内容高度/滚动量爆炸
        const qint32 slot = accepted[index].order;
        if (slot < 0 || slot >= static_cast<qint32>(kMaxLaunchPadItems) || usedSlots.contains(slot))
        {
            needsSlot.append(index);
            continue;
        }
        usedSlots.insert(slot);
    }
    qint32 candidate = 0;
    for (const qsizetype index : needsSlot)
    {
        while (usedSlots.contains(candidate))
        {
            ++candidate;
        }
        accepted[index].order = candidate;
        usedSlots.insert(candidate);
    }
    return accepted;
}
}  // namespace

LaunchPadItemsStore::LaunchPadItemsStore(QString filePath) : m_filePath(std::move(filePath))
{
}

QString LaunchPadItemsStore::defaultFilePath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return QDir(dir).absoluteFilePath(QString::fromLatin1(kConfigFileName));
}

QString LaunchPadItemsStore::filePath() const
{
    return m_filePath;
}

bool LaunchPadItemsStore::load(QList<LaunchPadItem>& items, QString* error) const
{
    return load(items, nullptr, error);
}

bool LaunchPadItemsStore::load(QList<LaunchPadItem>& items, LaunchPadSettings* settings,
                               QString* error) const
{
    setError(error, QString());
    const QFileInfo info(m_filePath);
    if (!info.exists())
    {
        // 首次运行：启动台就是空的，不算失败；设置段缺失，输出内置默认值
        items.clear();
        if (settings != nullptr)
        {
            *settings = LaunchPadSettings{};
        }
        return true;
    }

    // 条目配置同样给一个上界：手误写入超大文件时不把整文件读进内存
    constexpr qint64 kMaxItemsConfigBytes = 8 * 1024 * 1024;
    const core::JsonFileResult read = core::readJsonObjectFile(m_filePath, kMaxItemsConfigBytes);
    switch (read.status)
    {
        case core::JsonFileStatus::Ok:
            break;
        case core::JsonFileStatus::Missing:
            // 上面的 exists() 已处理首次运行；这里只可能是判存与打开之间被删的竞态
            setError(error,
                     QStringLiteral("启动台条目配置不存在：%1").arg(core::toUserPath(m_filePath)));
            return false;
        case core::JsonFileStatus::ReadFailed:
            setError(
                error,
                QStringLiteral("读取启动台条目配置失败：%1").arg(core::toUserPath(m_filePath)));
            return false;
        case core::JsonFileStatus::OpenFailed:
            setError(
                error,
                QStringLiteral("无法打开启动台条目配置：%1").arg(core::toUserPath(m_filePath)));
            return false;
        case core::JsonFileStatus::TooLarge:
            setError(error, QStringLiteral("启动台条目配置过大：%1（上限 %2 字节）")
                                .arg(core::toUserPath(m_filePath))
                                .arg(kMaxItemsConfigBytes));
            return false;
        case core::JsonFileStatus::ParseFailed:
            setError(error, QStringLiteral("启动台条目配置解析失败：%1（偏移 %2）")
                                .arg(read.detail)
                                .arg(read.offset));
            return false;
        case core::JsonFileStatus::NotObject:
            setError(error, QStringLiteral("启动台条目配置根节点不是 JSON 对象：%1")
                                .arg(core::toUserPath(m_filePath)));
            return false;
    }

    const QJsonObject root = read.object;
    // version 必须显式存在：缺失时按当前版本硬读，会在将来升级结构后把新结构当旧结构解析、
    // 再写回时抹掉不认识的字段。宁可拒绝并要求用户修文件，也不冒丢数据的风险
    const QJsonValue versionValue = root.value(keyVersion());
    if (!versionValue.isDouble())
    {
        qCWarning(lcLaunchPadStore)
            << "launchpad items config has no integer version:" << core::toUserPath(m_filePath);
        setError(error, QStringLiteral("启动台条目配置缺少 version 字段（本程序支持 %1）：%2")
                            .arg(kConfigVersion)
                            .arg(core::toUserPath(m_filePath)));
        return false;
    }
    // 无法表示为 int 的数字（1.5、1e30）用 -1 兜底落到「版本不受支持」，不能回退成当前版本放行
    const qint32 version = versionValue.toInt(-1);
    if (version != kConfigVersion)
    {
        // 拒绝而不是「按旧结构硬读」：用户条目是唯一数据源，读错结构后再写盘会丢数据
        qCWarning(lcLaunchPadStore) << "unsupported launchpad items config version:" << version
                                    << "expected" << kConfigVersion;
        setError(error, QStringLiteral("启动台条目配置版本不受支持：%1（本程序支持 %2）")
                            .arg(version)
                            .arg(kConfigVersion));
        return false;
    }

    const QJsonValue itemsValue = root.value(keyItems());
    if (!itemsValue.isArray())
    {
        // 字段结构整体错误时静默当空集合会让用户以为条目全丢了，直接报错更可排查
        setError(error, QStringLiteral("启动台条目配置的 items 不是数组：%1")
                            .arg(core::toUserPath(m_filePath)));
        return false;
    }

    const QJsonArray array = itemsValue.toArray();
    QList<LaunchPadItem> parsed;
    parsed.reserve(qMin(static_cast<qsizetype>(array.size()), kMaxLaunchPadItems));
    for (qsizetype index = 0; index < array.size(); ++index)
    {
        const QJsonValue element = array.at(index);
        if (!element.isObject())
        {
            qCWarning(lcLaunchPadStore) << "drop non-object launchpad item at index" << index;
            continue;
        }
        QString itemError;
        const std::optional<LaunchPadItem> item = fromJson(element.toObject(), &itemError);
        if (!item.has_value())
        {
            qCWarning(lcLaunchPadStore) << "drop launchpad item at index" << index << itemError;
            continue;
        }
        parsed.append(*item);
    }

    // 解析成功后才提交，失败时调用方的原列表保持不变
    items = normalizedItems(parsed, true);
    if (settings != nullptr)
    {
        *settings = parseSettings(root);
    }
    qCInfo(lcLaunchPadStore) << "launchpad items loaded:" << items.size() << "from"
                             << core::toUserPath(m_filePath);
    return true;
}

bool LaunchPadItemsStore::save(const QList<LaunchPadItem>& items, QString* error) const
{
    // 只改条目的调用方不该把设置抹掉：先读回文件里已有的设置段再写回（read-modify-write）。
    // 读不出来（文件不存在或损坏）时用默认设置，至少不因为设置解析失败而拒绝保存条目
    LaunchPadSettings existing;
    if (QFileInfo::exists(m_filePath))
    {
        QList<LaunchPadItem> ignored;
        QString readError;
        if (!load(ignored, &existing, &readError))
        {
            qCWarning(lcLaunchPadStore)
                << "keep existing settings failed, use defaults:" << readError;
            existing = LaunchPadSettings{};
        }
    }
    return save(items, existing, error);
}

bool LaunchPadItemsStore::save(const QList<LaunchPadItem>& items, const LaunchPadSettings& settings,
                               QString* error) const
{
    return save(items, std::optional<LaunchPadSettings>(settings), error);
}

bool LaunchPadItemsStore::save(const QList<LaunchPadItem>& items,
                               const std::optional<LaunchPadSettings>& settings,
                               QString* error) const
{
    setError(error, QString());
    const QFileInfo info(m_filePath);
    if (!info.dir().exists() && !QDir().mkpath(info.absolutePath()))
    {
        setError(error, QStringLiteral("无法创建启动台条目配置目录：%1")
                            .arg(core::toUserPath(info.absolutePath())));
        return false;
    }

    // 写盘前跑一遍归一化，保证「写进去的内容」与「读回来的内容」一致（order 无空洞、id 非空）；
    // 但保留 target 暂时不可达的条目，避免拔掉 U 盘就把用户配置写少了
    const QList<LaunchPadItem> normalized = normalizedItems(items, false);
    QJsonArray array;
    for (const LaunchPadItem& item : normalized)
    {
        array.append(toJson(item));
    }
    QJsonObject root;
    root.insert(keyVersion(), kConfigVersion);
    root.insert(keyItems(), array);
    if (settings.has_value())
    {
        // 设置与条目同一个文件：一次原子写就同时落盘，不会出现「条目存了、设置没存」的半截状态。
        // 写入前同样过一遍 clampLaunchPadSettings()：否则程序化调用方写入的越界值要等到
        // 下次 load() 才被夹回，等于「写进去的」和「读回来的」不一致
        root.insert(keySettings(), settingsToJson(clampLaunchPadSettings(*settings)));
    }

    // 原子写（core::writeJsonObjectFile）：写临时文件后替换，断电或崩溃不会留下半个 JSON
    const core::JsonWriteResult write = core::writeJsonObjectFile(m_filePath, root);
    switch (write.status)
    {
        case core::JsonWriteStatus::Ok:
            break;
        case core::JsonWriteStatus::OpenFailed:
            setError(
                error,
                QStringLiteral("无法写入启动台条目配置：%1").arg(core::toUserPath(m_filePath)));
            return false;
        case core::JsonWriteStatus::WriteIncomplete:
            setError(error, QStringLiteral("启动台条目配置写入不完整：%1（%2 / %3 字节）")
                                .arg(core::toUserPath(m_filePath))
                                .arg(write.written)
                                .arg(write.expected));
            return false;
        case core::JsonWriteStatus::CommitFailed:
            setError(
                error,
                QStringLiteral("启动台条目配置提交失败：%1").arg(core::toUserPath(m_filePath)));
            return false;
    }
    return true;
}
}  // namespace my_dock::launcher
