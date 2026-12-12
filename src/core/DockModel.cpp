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
#include "core/detail/DockSettingsJson.hpp"

namespace my_dock::core
{
using namespace detail;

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
