/**
 * @file   DockSettingsJson.hpp
 * @brief  Dock 设置的 JSON 键名、归一化与旧版配置迁移。
 *
 * @details
 * 设置的序列化规则集中在 `core::detail`：键名、取值夹取、边缘方向与字符串互转、旧版配置迁移，
 * 以及从整份配置对象读出 `DockSettings`。`DockModel` 只负责读写流程与条目映射。
 */
#pragma once

#include <QJsonObject>
#include <QString>
#include <Qt>

#include "core/DockModel.hpp"

namespace my_dock::core::detail
{
QString keySettings();
QString keyAutoHide();
QString keyReserveWorkArea();
QString keyAutoStart();
QString keyDesktopIconsHidden();
QString keyEdge();
QString keySkin();
QString keyCornerRadius();
QString keyOpacity();
QString keyHotkeys();
QString keyIconSize();
QString keyIconSpacing();
QString keyMainAxisPadding();
QString keyMagnifyPercent();
QString keyHideDelayMs();
QString keyRenderFps();
QString keyShowRunDot();
QString keyShowHoverPreview();
QString keyHideItemNames();
QString keyFolderMenuVisibleItems();
qint32 readIntClamped(const QJsonObject& object, const QString& key, qint32 fallback,
                      qint32 minimum, qint32 maximum);
DockSettings normalizedSettings(const DockSettings& settings);
QString edgeToString(Qt::Edge edge);
Qt::Edge edgeFromString(const QString& text);
bool migrateLegacyConfig(qint32 configVersion, DockSettings* settings, QList<DockItem>* items);
DockSettings parseSettingsObject(const QJsonObject& root);
}  // namespace my_dock::core::detail
