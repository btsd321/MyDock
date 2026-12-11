/**
 * @file   WidgetStoreSupport.hpp
 * @brief  小部件存储的 JSON 键名、数据文件名与文件读写工具。
 *
 * @details 提供小部件存储用到的一组纯工具：JSON 键名、数据文件名的合法性校验与清洗、
 *          以及带大小上限的 JSON 读写。它们在 `detail` 命名空间里，不属于对外契约。
 */
#pragma once

#include <QJsonObject>
#include <QList>
#include <QPoint>
#include <QString>

#include "widgets/host/WidgetStore.hpp"

namespace my_dock::widgets::detail
{
/// 数据文件名的最大长度（不含扩展名）。
constexpr qint32 kMaxDataFileNameLength = 64;

QString keyVersion();
QString keyInstances();
QString keyId();
QString keyType();
QString keyScreen();
QString keyPosition();
QString keyX();
QString keyY();
QString keyScale();
QString keyLocked();
QString keyVisible();
QString keyQuarantined();
QString keySettings();
QString keyLoading();
QString dataDirectoryName();
QString widgetStoreFileName();
QString hostStateFileName();

qint32 clampAxis(qint64 value, qint64 start, qint64 span, qint64 size);
const WidgetScreen* findScreenByName(const QList<WidgetScreen>& screens, const QString& name);
const WidgetScreen* findScreenByPoint(const QList<WidgetScreen>& screens, const QPoint& center);
bool readBool(const QJsonObject& object, const QString& key, bool fallback);
bool isSafeFileNameCharacter(QChar character);
bool isReservedWindowsName(const QString& name);
bool writeJsonFile(const QString& path, const QJsonObject& root, QString* error);
QString defaultDataDirectoryFor(const QString& configDirectory);
bool readJsonFile(const QString& path, QJsonObject* root, QString* error);
QList<WidgetInstance> checkedInstances(const QList<WidgetInstance>& input,
                                       const QList<WidgetScreen>& screens, const char* source);
}  // namespace my_dock::widgets::detail
