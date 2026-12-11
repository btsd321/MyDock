/**
 * @file   DockSettingsJson.cpp
 * @brief  Dock 设置序列化的实现：键名、归一化、边缘互转与旧版迁移。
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
Q_DECLARE_LOGGING_CATEGORY(lcModel)
}  // namespace my_dock::core

namespace my_dock::core::detail
{
/// 圆角覆盖的合法区间，-1 表示跟随皮肤（docs/skin-format.md §3 的 0–48 加哨兵）。
constexpr qint32 kMinCornerRadiusOverride = -1;
constexpr qint32 kMaxCornerRadiusOverride = 48;
/// 透明度覆盖的合法区间，-1 表示跟随皮肤（docs/skin-format.md §2 的 0–100 加哨兵）。
constexpr qint32 kMinOpacityOverride = -1;
constexpr qint32 kMaxOpacityOverride = 100;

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
}  // namespace my_dock::core::detail
