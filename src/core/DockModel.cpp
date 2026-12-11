/**
 * @file   DockModel.cpp
 * @brief  dock 配置模型的 JSON 读写实现。
 *
 * @details
 * 读取流程：文件不存在 → 生成默认条目并立即落盘；文件存在 → 解析 JSON，
 * 逐条还原并过滤缺少 id / target 的脏数据。写入流程：QSaveFile 原子替换。
 *
 * @note
 * - 配置版本号写在根部，后续做字段迁移时按版本分支处理。
 * - 默认条目只引用系统自带程序，不依赖任何第三方素材。
 * - JSON 键名集中在匿名命名空间的常量里，读写成对出现，避免字符串散落导致漏改。
 *
 * @warning 读取失败时不要清空内存中的条目，否则 UI 会突然变空；保留旧数据并返回错误。
 */
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QStandardPaths>
#include <Qt>
#include <algorithm>
#include <utility>

#include "core/DockModel.hpp"
#include "core/ErrorReport.hpp"
#include "core/HotkeyText.hpp"
#include "core/ItemClassTraits.hpp"
#include "core/JsonFile.hpp"
#include "core/PathText.hpp"

namespace my_dock::core
{
Q_LOGGING_CATEGORY(lcModel, "mydock.core.model")

namespace
{
/// 配置格式版本，字段结构或默认值变化时递增。
// v2：默认停靠边由「右侧」改为「底部」，并移除 v1 的两个默认条目（见 migrateLegacyConfig()）
// v3：悬停放大默认值由 25% 改为 60%，把「旧默认值 25」一次性迁移到 60（见 migrateLegacyConfig()）
// v4：「列表菜单」（Folder + 空 target）的文件夹图标换成专属 list-menu 图标（见
// migrateLegacyConfig()）
constexpr qint32 kConfigVersion = 4;
/// 配置文件的第一个版本号；缺 version 字段的文件按它处理（见 load()）。
constexpr qint32 kFirstConfigVersion = 1;
/// 配置文件名。
const char kConfigFileName[] = "dock.json";
/// 圆角覆盖的合法区间，-1 表示跟随皮肤（docs/skin-format.md §3 的 0–48 加哨兵）。
constexpr qint32 kMinCornerRadiusOverride = -1;
constexpr qint32 kMaxCornerRadiusOverride = 48;
/// 透明度覆盖的合法区间，-1 表示跟随皮肤（docs/skin-format.md §2 的 0–100 加哨兵）。
constexpr qint32 kMinOpacityOverride = -1;
constexpr qint32 kMaxOpacityOverride = 100;

// ---- JSON 键名：写入与读取共用，避免键名在四处各写一遍 ----
// 用函数返回 QStringLiteral，而不是命名空间级 QString 常量：
// 后者属于静态存储期的非平凡构造，clang-tidy 会报 throwing-static-initialization。
QString keyVersion()
{
    return QStringLiteral("version");
}

QString keyItems()
{
    return QStringLiteral("items");
}

QString keySettings()
{
    return QStringLiteral("settings");
}

QString keyAutoHide()
{
    return QStringLiteral("autoHide");
}

QString keyReserveWorkArea()
{
    return QStringLiteral("reserveWorkArea");
}

/**
 * @brief `settings.autoStart` 的 JSON 键名。
 * @return `autoStart`。
 */
QString keyAutoStart()
{
    return QStringLiteral("autoStart");
}

/**
 * @brief `settings.desktopIconsHidden` 的 JSON 键名。
 * @return `desktopIconsHidden`。
 */
QString keyDesktopIconsHidden()
{
    return QStringLiteral("desktopIconsHidden");
}

QString keyEdge()
{
    return QStringLiteral("edge");
}

QString keySkin()
{
    return QStringLiteral("skin");
}

QString keyCornerRadius()
{
    return QStringLiteral("cornerRadius");
}

QString keyOpacity()
{
    return QStringLiteral("opacity");
}

QString keyHotkeys()
{
    return QStringLiteral("hotkeys");
}

QString keyIconSize()
{
    return QStringLiteral("iconSize");
}

QString keyIconSpacing()
{
    return QStringLiteral("iconSpacing");
}

QString keyMainAxisPadding()
{
    return QStringLiteral("mainAxisPadding");
}

QString keyMagnifyPercent()
{
    return QStringLiteral("magnifyPercent");
}

QString keyHideDelayMs()
{
    return QStringLiteral("hideDelayMs");
}

QString keyRenderFps()
{
    return QStringLiteral("renderFps");
}

QString keyShowRunDot()
{
    return QStringLiteral("showRunDot");
}

QString keyShowHoverPreview()
{
    return QStringLiteral("showHoverPreview");
}

QString keyHideItemNames()
{
    return QStringLiteral("hideItemNames");
}

QString keyFolderMenuVisibleItems()
{
    return QStringLiteral("folderMenuVisibleItems");
}

/**
 * @brief 读一个整数设置并截断到合法区间。
 * @param object settings 对象。
 * @param key JSON 键名。
 * @param fallback 字段缺失或不是数字时使用的默认值。
 * @param minimum 合法下界。
 * @param maximum 合法上界。
 * @return 截断到 [minimum, maximum] 的整数；越界值会被夹到边界而不是悄悄回到默认值。
 * @note 用 toDouble() 再截断：QJsonValue::toInt() 对超出 int 范围的数字（如 1e12）
 *       直接返回默认值，「越界截断」会静默变成「回到跟随皮肤」。
 */
qint32 readIntClamped(const QJsonObject& object, const QString& key, qint32 fallback,
                      qint32 minimum, qint32 maximum)
{
    const QJsonValue value = object.value(key);
    if (!value.isDouble())
    {
        return fallback;
    }
    const qreal clamped =
        qBound(static_cast<qreal>(minimum), value.toDouble(), static_cast<qreal>(maximum));
    return static_cast<qint32>(clamped);
}

/**
 * @brief 归一化设置：皮肤标识为空时退回默认，覆盖值截断到合法区间，快捷键文本规范化。
 * @param settings 待归一化的设置。
 * @return 合法区间内的设置副本。
 * @note 读取与写入两条路径都要用：否则 setSettings() 收到的越界值会原样落盘，
 *       「settings() 恒在合法区间」的约定就不成立了。
 */
DockSettings normalizedSettings(const DockSettings& settings)
{
    DockSettings result = settings;
    if (result.skin.trimmed().isEmpty())
    {
        result.skin = QStringLiteral("default");
    }
    result.cornerRadius =
        qBound(kMinCornerRadiusOverride, result.cornerRadius, kMaxCornerRadiusOverride);
    result.opacity = qBound(kMinOpacityOverride, result.opacity, kMaxOpacityOverride);
    result.iconSize = qBound(kMinIconSize, result.iconSize, kMaxIconSize);
    result.iconSpacing = qBound(-1, result.iconSpacing, kMaxIconSpacing);
    result.mainAxisPadding = qBound(-1, result.mainAxisPadding, kMaxMainAxisPadding);
    result.magnifyPercent = qBound(0, result.magnifyPercent, kMaxMagnifyPercent);
    result.hideDelayMs = qBound(0, result.hideDelayMs, kMaxHideDelayMs);
    result.renderFps = snapRenderFps(qBound(kMinRenderFps, result.renderFps, kMaxRenderFps));
    result.folderMenuVisibleItems = qBound(
        kMinFolderMenuVisibleItems, result.folderMenuVisibleItems, kMaxFolderMenuVisibleItems);

    // 快捷键：空串是合法值（禁用）。无法解析的文本一律当禁用处理，**不回落到默认值**——
    // 用户手改配置写错一个字符（如 Alt+Dd）时，回落默认值会静默注册一个他没选的系统级热键，
    // 还可能抢走浏览器等程序的按键；宁可禁用，由用户自己去设置里重新选。
    for (qsizetype index = 0; index < kHotkeyCount; ++index)
    {
        const QString text = hotkeyFieldText(result.hotkeys, index);
        QString canonical;
        const HotkeyTextState state = parseHotkeyText(text, &canonical);
        if (state == HotkeyTextState::Invalid)
        {
            qCWarning(lcModel) << "无法解析的快捷键文本，已禁用该动作：" << text.trimmed();
            canonical.clear();
        }
        setHotkeyFieldText(&result.hotkeys, index, canonical);
    }
    return result;
}

QString edgeToString(Qt::Edge edge)
{
    switch (edge)
    {
        case Qt::TopEdge:
            return QStringLiteral("top");
        case Qt::LeftEdge:
            return QStringLiteral("left");
        case Qt::RightEdge:
            return QStringLiteral("right");
        case Qt::BottomEdge:
        default:
            return QStringLiteral("bottom");
    }
}

Qt::Edge edgeFromString(const QString& text)
{
    if (text == QStringLiteral("top"))
    {
        return Qt::TopEdge;
    }
    if (text == QStringLiteral("left"))
    {
        return Qt::LeftEdge;
    }
    if (text == QStringLiteral("right"))
    {
        return Qt::RightEdge;
    }
    return Qt::BottomEdge;
}

QString keyId()
{
    return QStringLiteral("id");
}

QString keyName()
{
    return QStringLiteral("name");
}

QString keyClass()
{
    return QStringLiteral("class");
}

QString keyTarget()
{
    return QStringLiteral("target");
}

QString keyIcon()
{
    return QStringLiteral("icon");
}

QString keyNote()
{
    return QStringLiteral("note");
}

QString keyChildren()
{
    return QStringLiteral("children");
}

/**
 * @brief 通过 PATH 查找系统自带程序。
 * @param executable 程序名，例如 "notepad.exe"。
 * @return 绝对路径；找不到时返回空字符串。
 * @note 系统工具位于 System32，PATH 已覆盖，比硬编码目录更稳。
 */
QString findSystemExecutable(const QString& executable)
{
    const QString path = QStandardPaths::findExecutable(executable);
    return path.isEmpty() ? QString() : core::toUserPath(path);
}

/**
 * @brief 把 JSON 数组解析成有效条目列表。
 * @param array 配置中的 items 数组。
 * @return 过滤掉非对象、缺少 id 或 target 之后的条目。
 * @note 这里只做结构校验，不做字段语义补全（补全在 fromJson 内完成）。
 */
QList<DockItem> parseItems(const QJsonArray& array)
{
    QList<DockItem> items;
    items.reserve(array.size());
    // 按索引遍历：QJsonArray 的迭代器返回引用代理，直接绑定 QJsonValue& 会触发隐式转换
    for (qsizetype index = 0; index < array.size(); ++index)
    {
        const QJsonValue value = array.at(index);
        if (!value.isObject())
        {
            continue;
        }
        DockItem item = DockModel::fromJson(value.toObject());
        // 需要 target 的类型由能力表决定（App / Url）；回收站、电源、启动台、Folder 不需要
        const bool missingRequired =
            traitsOf(item.itemClass).requiresTarget && item.target.isEmpty();
        if (item.id.isEmpty() || missingRequired)
        {
            continue;
        }
        items.append(item);
    }
    return items;
}
/**
 * @brief 按配置版本把老配置迁移到当前形态。
 * @param configVersion 文件里的版本号。
 * @param settings 读出的设置，可就地修改。
 * @param items 读出的条目，可就地增删改。
 * @return 迁移确实改了内容返回 true（调用方据此回写版本号）。
 * @note 每个迁移都按版本号一次性生效：v1 移除已收进应用中心的默认条目、v3 把旧默认放大
 *       25% 抬到 60%、v4 给「列表菜单」换专属图标。用户显式改过的东西不再覆盖。
 */
bool migrateLegacyConfig(qint32 configVersion, DockSettings* settings, QList<DockItem>* items)
{
    bool changed = false;
    // v1 的默认停靠边是右侧（写进了配置），升级时一次性迁回底部；
    // 用户之后在 Dock 设置里选别的边会写成新版本配置，不再被覆盖
    if (configVersion < 2 && settings->edge == Qt::RightEdge)
    {
        // 只改「旧默认值」：v1 里用户显式选过 top / left / bottom 的保持不变
        settings->edge = Qt::BottomEdge;
        changed = true;
    }
    // v2 的悬停放大默认值是 25%：升到 v3 时抬到新默认 60%，否则老配置里写死的旧默认值
    // 会让「默认值改大」永远不生效。只把 25 当迁移信号——语义上这仍是 v3 之前的文件
    if (configVersion < 3 && settings->magnifyPercent == 25)
    {
        settings->magnifyPercent = 60;
        changed = true;
    }
    // v4：「列表菜单」（Folder 且没有 target）早期借用了文件夹图标，和真正的文件夹快捷方式
    // 长得一样。只认「空 target + 恰好是文件夹图标」，用户自定义过图标就不动
    if (configVersion < 4)
    {
        for (DockItem& item : *items)
        {
            if (item.itemClass == ItemClass::Folder && item.target.isEmpty() &&
                item.iconPath == QStringLiteral(":/icons/app/folder.png"))
            {
                item.iconPath = QStringLiteral(":/icons/app/list-menu.png");
                changed = true;
            }
        }
    }
    // v1 的默认条目里带「计算器 / 截图工具」：已收进应用中心，升级时从 dock 上移除
    if (configVersion < 2)
    {
        // 只删「旧默认条目」：id / 类型 / 目标三者都匹配才动手，避免误删用户同 id 的自建条目
        const QList<DockItem> before = *items;
        items->erase(
            std::remove_if(items->begin(), items->end(),
                           [](const DockItem& item)
                           {
                               const bool isCalc = item.id == QStringLiteral("calc") &&
                                                   item.itemClass == ItemClass::App &&
                                                   item.target.endsWith(QStringLiteral("calc.exe"));
                               const bool isShot =
                                   item.id == QStringLiteral("snippingtool") &&
                                   item.itemClass == ItemClass::App &&
                                   item.target.endsWith(QStringLiteral("snippingtool.exe"));
                               return isCalc || isShot;
                           }),
            items->end());
        if (items->isEmpty())
        {
            // 全是这两个条目时不能留下空 dock：退回默认条目（这也是一次改动，要写回版本号）
            *items = DockModel::defaultItems();
            changed = true;
        }
        else if (items->size() != before.size())
        {
            changed = true;
        }
    }
    return changed;
}

/**
 * @brief 从根对象解析设置项（缺键或类型不符时保持默认值，越界夹到合法区间）。
 * @param root 配置根对象。
 * @return 设置。
 */
DockSettings parseSettingsObject(const QJsonObject& root)
{
    const QJsonObject settingsObject = root.value(keySettings()).toObject();
    DockSettings loadedSettings;
    loadedSettings.autoHide = settingsObject.value(keyAutoHide()).toBool(loadedSettings.autoHide);
    loadedSettings.reserveWorkArea =
        settingsObject.value(keyReserveWorkArea()).toBool(loadedSettings.reserveWorkArea);
    // 缺键 / 类型不符时保持默认关闭：老配置里没有自启动项，不能凭猜测写注册表
    loadedSettings.autoStart =
        settingsObject.value(keyAutoStart()).toBool(loadedSettings.autoStart);
    // 缺键 / 类型不符时保持默认「不隐藏」：老配置没有这个偏好，不能擅自隐藏用户图标
    loadedSettings.desktopIconsHidden =
        settingsObject.value(keyDesktopIconsHidden()).toBool(loadedSettings.desktopIconsHidden);
    const QString edgeStr = settingsObject.value(keyEdge()).toString();
    if (!edgeStr.isEmpty())
    {
        loadedSettings.edge = edgeFromString(edgeStr);
    }
    // 皮肤标识：空串（或非字符串）视为未配置，保住默认的 "default"
    const QString skinId = settingsObject.value(keySkin()).toString().trimmed();
    if (!skinId.isEmpty())
    {
        loadedSettings.skin = skinId;
    }
    // 覆盖值：类型不符时用默认值（-1 跟随皮肤），越界则截断到合法区间
    loadedSettings.cornerRadius =
        readIntClamped(settingsObject, keyCornerRadius(), loadedSettings.cornerRadius,
                       kMinCornerRadiusOverride, kMaxCornerRadiusOverride);
    loadedSettings.opacity = readIntClamped(settingsObject, keyOpacity(), loadedSettings.opacity,
                                            kMinOpacityOverride, kMaxOpacityOverride);
    // 布局与行为偏好：缺键时保持默认值，越界夹到区间（与覆盖值同一套写法）
    loadedSettings.iconSize = readIntClamped(settingsObject, keyIconSize(), loadedSettings.iconSize,
                                             kMinIconSize, kMaxIconSize);
    loadedSettings.iconSpacing = readIntClamped(settingsObject, keyIconSpacing(),
                                                loadedSettings.iconSpacing, -1, kMaxIconSpacing);
    loadedSettings.mainAxisPadding =
        readIntClamped(settingsObject, keyMainAxisPadding(), loadedSettings.mainAxisPadding, -1,
                       kMaxMainAxisPadding);
    loadedSettings.magnifyPercent = readIntClamped(
        settingsObject, keyMagnifyPercent(), loadedSettings.magnifyPercent, 0, kMaxMagnifyPercent);

    loadedSettings.hideDelayMs = readIntClamped(settingsObject, keyHideDelayMs(),
                                                loadedSettings.hideDelayMs, 0, kMaxHideDelayMs);
    loadedSettings.renderFps = snapRenderFps(readIntClamped(
        settingsObject, keyRenderFps(), loadedSettings.renderFps, kMinRenderFps, kMaxRenderFps));
    loadedSettings.showRunDot =
        settingsObject.value(keyShowRunDot()).toBool(loadedSettings.showRunDot);
    loadedSettings.showHoverPreview =
        settingsObject.value(keyShowHoverPreview()).toBool(loadedSettings.showHoverPreview);
    loadedSettings.hideItemNames =
        settingsObject.value(keyHideItemNames()).toBool(loadedSettings.hideItemNames);
    loadedSettings.folderMenuVisibleItems = readIntClamped(
        settingsObject, keyFolderMenuVisibleItems(), loadedSettings.folderMenuVisibleItems,
        kMinFolderMenuVisibleItems, kMaxFolderMenuVisibleItems);

    // 快捷键：缺键或类型不符时保持默认值，空串保持禁用
    const QJsonObject hotkeyObject = settingsObject.value(keyHotkeys()).toObject();
    for (qsizetype index = 0; index < kHotkeyCount; ++index)
    {
        const QJsonValue value = hotkeyObject.value(hotkeyJsonKey(index));
        if (value.isString())
        {
            setHotkeyFieldText(&loadedSettings.hotkeys, index, value.toString());
        }
    }
    return loadedSettings;
}

}  // namespace

DockModel::DockModel(QString filePath) : m_filePath(std::move(filePath))
{
}

bool DockModel::load(QString* error)
{
    setError(error, QString());
    m_loadFailed = false;

    const QFileInfo info(m_filePath);
    if (!info.exists())
    {
        // 首次运行：写入默认条目，保证 dock 立即有内容可点
        m_items = defaultItems();
        return save(error);
    }

    // 配置是人工可编辑的：给一个上界，避免手误写入超大文件时把整个文件读进内存
    constexpr qint64 kMaxConfigBytes = 8 * 1024 * 1024;
    const core::JsonFileResult read = core::readJsonObjectFile(m_filePath, kMaxConfigBytes);
    switch (read.status)
    {
        case core::JsonFileStatus::Ok:
            break;
        case core::JsonFileStatus::Missing:
            // 上面的 exists() 已处理首次运行；这里只可能是判存与打开之间被删的竞态
            setError(error, QStringLiteral("配置文件不存在：%1").arg(core::toUserPath(m_filePath)));
            m_loadFailed = true;
            return false;
        case core::JsonFileStatus::ReadFailed:
            setError(error,
                     QStringLiteral("读取配置文件失败：%1").arg(core::toUserPath(m_filePath)));
            m_loadFailed = true;
            return false;
        case core::JsonFileStatus::OpenFailed:
            setError(error,
                     QStringLiteral("无法打开配置文件：%1").arg(core::toUserPath(m_filePath)));
            m_loadFailed = true;
            return false;
        case core::JsonFileStatus::TooLarge:
            setError(error, QStringLiteral("配置文件过大：%1（上限 %2 字节）")
                                .arg(core::toUserPath(m_filePath))
                                .arg(kMaxConfigBytes));
            m_loadFailed = true;
            return false;
        case core::JsonFileStatus::ParseFailed:
            setError(error, QStringLiteral("配置文件解析失败：%1（偏移 %2）")
                                .arg(read.detail)
                                .arg(read.offset));
            m_loadFailed = true;
            return false;
        case core::JsonFileStatus::NotObject:
            setError(
                error,
                QStringLiteral("配置文件根节点必须是对象：%1").arg(core::toUserPath(m_filePath)));
            m_loadFailed = true;
            return false;
    }

    const QJsonObject root = read.object;
    DockSettings loadedSettings = parseSettingsObject(root);
    // 缺 version 的极旧配置按 v1 处理：缺省值不能跟着 kConfigVersion 走，
    // 否则版本号一涨，这些文件就跳过了 v1→v2 那一段迁移
    const qint32 configVersion = root.value(keyVersion()).toInt(kFirstConfigVersion);

    QList<DockItem> loaded = parseItems(root.value(keyItems()).toArray());
    // 按版本把老配置迁移到当前形态：改过内容就回写版本号，避免每次启动都重跑
    if (migrateLegacyConfig(configVersion, &loadedSettings, &loaded))
    {
        m_migratedConfig = true;
    }
    if (loaded.isEmpty())
    {
        setError(error,
                 QStringLiteral("配置文件没有可用条目：%1").arg(core::toUserPath(m_filePath)));
        m_loadFailed = true;
        return false;
    }

    m_items = std::move(loaded);
    // 统一走一遍归一化：读取路径与 setSettings() 用同一套规则，避免两处口径漂移
    m_settings = normalizedSettings(loadedSettings);
    if (m_migratedConfig)
    {
        // 迁移成功后立刻写回当前版本号：否则每次启动都要重跑一遍迁移逻辑
        QString saveError;
        if (!save(&saveError))
        {
            qCWarning(lcModel) << "save migrated config failed:" << saveError;
        }
        m_migratedConfig = false;
    }
    return true;
}

bool DockModel::save(QString* error) const
{
    setError(error, QString());
    if (m_loadFailed)
    {
        // 读失败后内存里是空列表：此时写盘会覆盖用户仍可能修复的配置文件
        setError(
            error,
            QStringLiteral("配置文件未成功加载，拒绝覆盖：%1").arg(core::toUserPath(m_filePath)));
        return false;
    }

    const QFileInfo info(m_filePath);
    if (!info.dir().exists() && !QDir().mkpath(info.absolutePath()))
    {
        setError(error,
                 QStringLiteral("无法创建配置目录：%1").arg(core::toUserPath(info.absolutePath())));
        return false;
    }

    QJsonArray array;
    for (const DockItem& item : m_items)
    {
        array.append(toJson(item));
    }

    QJsonObject settingsObject;
    const DockSettings normalized = normalizedSettings(m_settings);
    settingsObject.insert(keyAutoHide(), normalized.autoHide);
    settingsObject.insert(keyReserveWorkArea(), normalized.reserveWorkArea);
    settingsObject.insert(keyAutoStart(), normalized.autoStart);
    settingsObject.insert(keyDesktopIconsHidden(), normalized.desktopIconsHidden);
    settingsObject.insert(keyEdge(), edgeToString(normalized.edge));
    settingsObject.insert(keySkin(), normalized.skin);
    settingsObject.insert(keyCornerRadius(), normalized.cornerRadius);
    settingsObject.insert(keyOpacity(), normalized.opacity);
    settingsObject.insert(keyIconSize(), normalized.iconSize);
    settingsObject.insert(keyIconSpacing(), normalized.iconSpacing);
    settingsObject.insert(keyMainAxisPadding(), normalized.mainAxisPadding);
    settingsObject.insert(keyMagnifyPercent(), normalized.magnifyPercent);
    settingsObject.insert(keyHideDelayMs(), normalized.hideDelayMs);
    settingsObject.insert(keyRenderFps(), normalized.renderFps);
    settingsObject.insert(keyShowRunDot(), normalized.showRunDot);
    settingsObject.insert(keyShowHoverPreview(), normalized.showHoverPreview);
    settingsObject.insert(keyHideItemNames(), normalized.hideItemNames);
    settingsObject.insert(keyFolderMenuVisibleItems(), normalized.folderMenuVisibleItems);

    // 快捷键：6 个键全量写，未设置的动作写空串（显式表达「禁用」而不是靠缺键）
    QJsonObject hotkeyObject;
    for (qsizetype index = 0; index < kHotkeyCount; ++index)
    {
        hotkeyObject.insert(hotkeyJsonKey(index), hotkeyFieldText(normalized.hotkeys, index));
    }
    settingsObject.insert(keyHotkeys(), hotkeyObject);

    QJsonObject root;
    root.insert(keyVersion(), kConfigVersion);
    root.insert(keyItems(), array);
    root.insert(keySettings(), settingsObject);

    // 原子写（QSaveFile）：写临时文件后替换，断电或崩溃不会留下半个 JSON
    const core::JsonWriteResult write = core::writeJsonObjectFile(m_filePath, root);
    switch (write.status)
    {
        case core::JsonWriteStatus::Ok:
            break;
        case core::JsonWriteStatus::OpenFailed:
            setError(error,
                     QStringLiteral("无法写入配置文件：%1").arg(core::toUserPath(m_filePath)));
            return false;
        case core::JsonWriteStatus::WriteIncomplete:
            setError(error, QStringLiteral("配置文件写入不完整：%1（%2 / %3 字节）")
                                .arg(core::toUserPath(m_filePath))
                                .arg(write.written)
                                .arg(write.expected));
            return false;
        case core::JsonWriteStatus::CommitFailed:
            setError(error,
                     QStringLiteral("配置文件提交失败：%1").arg(core::toUserPath(m_filePath)));
            return false;
    }
    return true;
}

const QList<DockItem>& DockModel::items() const
{
    return m_items;
}

void DockModel::setItems(const QList<DockItem>& items)
{
    m_items = items;
}

const DockSettings& DockModel::settings() const
{
    return m_settings;
}

void DockModel::setSettings(const DockSettings& settings)
{
    // 归一化后再存：调用方可能传来越界的透明度/圆角或空皮肤标识
    m_settings = normalizedSettings(settings);
}

QString DockModel::filePath() const
{
    return m_filePath;
}

bool DockModel::loadFailed() const
{
    return m_loadFailed;
}

QString DockModel::defaultFilePath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return QDir(dir).absoluteFilePath(QString::fromLatin1(kConfigFileName));
}

QList<DockItem> DockModel::defaultItems()
{
    QList<DockItem> items;

    // 默认条目只保留「每天都要点一次」的入口：计算机 / 启动台 / 开始菜单负责找东西，
    // 命令提示符负责救急，设置 / 回收站 / 电源是常驻系统入口。
    // 画图、记事本这类「偶尔用一次」的工具已收进「应用中心」，不占默认 dock 的位置。
    // 图标来源：系统 shell 关联图标 + 内置线性 SVG（assets/icons/ui），不打包任何第三方素材。
    const struct
    {
        const char* id;
        const char* name;
        const char* target;
        ItemClass itemClass;
    } seeds[] = {
        // 「计算机」是 shell 命名空间而不是可执行文件：走 Url 类 + shell: URI，
        // 图标由 IconLoader 的「非文件 target」兜底分支固定为系统计算机图标
        {"computer", "计算机", "shell:MyComputerFolder", ItemClass::Url},
        {"launchpad", "启动台", "", ItemClass::Launchpad},
        {"startmenu", "开始菜单", "", ItemClass::StartMenu},
        {"cmd", "命令提示符", "", ItemClass::App},
        {"settings", "设置", "ms-settings:", ItemClass::Url},

        {"recycle", "回收站", "shell:RecycleBinFolder", ItemClass::Recycle},
        {"power", "电源", "", ItemClass::Power},
    };

    for (const auto& seed : seeds)
    {
        DockItem item;
        item.id = QString::fromLatin1(seed.id);
        item.name = QString::fromUtf8(seed.name);
        item.itemClass = seed.itemClass;
        item.target = QString::fromLatin1(seed.target);
        if (item.itemClass == ItemClass::App)
        {
            item.target = findSystemExecutable(QStringLiteral("%1.exe").arg(item.id));
            if (item.target.isEmpty())
            {
                continue;
            }
        }
        items.append(item);
    }

    return items;
}
QList<DockItem> DockModel::withDefaultsIfEmpty(QList<DockItem> items)
{
    return items.isEmpty() ? defaultItems() : items;
}

QJsonObject DockModel::toJson(const DockItem& item)
{
    QJsonObject object;
    object.insert(keyId(), item.id);
    object.insert(keyName(), item.name);
    object.insert(keyClass(), itemClassToString(item.itemClass));
    object.insert(keyTarget(), item.target);
    object.insert(keyIcon(), item.iconPath);
    object.insert(keyNote(), item.note);
    // 仅 Folder 条目写入 children；其余类型忽略，保持 JSON 精简
    if (traitsOf(item.itemClass).holdsChildren && !item.children.isEmpty())
    {
        QJsonArray childArray;
        for (const DockChildItem& child : item.children)
        {
            QJsonObject childObject;
            childObject.insert(keyId(), child.id);
            childObject.insert(keyName(), child.name);
            childObject.insert(keyClass(), itemClassToString(child.itemClass));
            childObject.insert(keyTarget(), child.target);
            childObject.insert(keyIcon(), child.iconPath);
            childObject.insert(keyNote(), child.note);
            // DockChildItem 不允许再嵌套 children（MENU 不支持子菜单）
            childArray.append(childObject);
        }
        object.insert(keyChildren(), childArray);
    }
    return object;
}

DockItem DockModel::fromJson(const QJsonObject& object)
{
    DockItem item;
    item.id = object.value(keyId()).toString();
    item.name = object.value(keyName()).toString();
    item.itemClass = itemClassFromString(object.value(keyClass()).toString());
    item.target = object.value(keyTarget()).toString();
    item.iconPath = object.value(keyIcon()).toString();
    item.note = object.value(keyNote()).toString();

    // 名称缺失时退回目标文件名，避免出现空白的提示文本
    if (item.name.isEmpty())
    {
        item.name = QFileInfo(item.target).completeBaseName();
    }

    // 容纳子条目的类型（目前只有 Folder）解析一层子列表，存入 DockChildItem
    if (traitsOf(item.itemClass).holdsChildren)
    {
        const QJsonArray childArray = object.value(keyChildren()).toArray();
        item.children.reserve(childArray.size());
        for (qsizetype i = 0; i < childArray.size(); ++i)
        {
            const QJsonValue childValue = childArray.at(i);
            if (!childValue.isObject())
            {
                continue;
            }
            const QJsonObject childObj = childValue.toObject();
            DockChildItem child;
            child.id = childObj.value(keyId()).toString();
            child.name = childObj.value(keyName()).toString();
            child.itemClass = itemClassFromString(childObj.value(keyClass()).toString());
            child.target = childObj.value(keyTarget()).toString();
            child.iconPath = childObj.value(keyIcon()).toString();
            child.note = childObj.value(keyNote()).toString();
            if (child.name.isEmpty())
            {
                child.name = QFileInfo(child.target).completeBaseName();
            }
            if (child.id.isEmpty())
            {
                continue;
            }
            // 子条目合法性统一查能力表：editableChild 排除 Power/Recycle/Launchpad，
            // 可启动子项必须有 target（与主 dock 层规则一致）
            const ItemClassTraits childTraits = traitsOf(child.itemClass);
            if (!childTraits.editableChild || (childTraits.launchable && child.target.isEmpty()))
            {
                continue;
            }
            item.children.append(child);
        }
    }

    return item;
}
}  // namespace my_dock::core
