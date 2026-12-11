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
/// 数据文件名主干的最大长度（不含扩展名）。
/// @note id 由宿主生成（`w-3f2a`），但 `widgets.json` 可手改；截断到 64 字符既避开
///       Windows 路径长度限制，也保证文件名不会长到无法定位。
constexpr qint32 kMaxDataFileNameLength = 64;

/// @brief 存储文件版本号字段的键名。
QString keyVersion();
/// @brief 实例列表字段的键名。
QString keyInstances();
/// @brief 实例 id 字段的键名。
QString keyId();
/// @brief 小部件类型字段的键名。
QString keyType();
/// @brief 屏幕标识字段的键名。
QString keyScreen();
/// @brief 位置区块字段的键名。
QString keyPosition();
/// @brief 位置区块里 x 字段的键名。
QString keyX();
/// @brief 位置区块里 y 字段的键名。
QString keyY();
/// @brief 缩放到字段的键名。
QString keyScale();
/// @brief 「锁定位置」字段的键名。
QString keyLocked();
/// @brief 「可见」字段的键名。
QString keyVisible();
/// @brief 「隔离（数据损坏）」字段的键名。
QString keyQuarantined();
/// @brief 小部件私有设置字段的键名。
QString keySettings();
/// @brief 「正在加载数据」字段的键名。
QString keyLoading();
/// @brief 数据目录的目录名。
QString dataDirectoryName();
/// @brief 存储文件名（`widgets.json`）。
QString widgetStoreFileName();
/// @brief 宿主状态文件名。
QString hostStateFileName();

/**
 * @brief 把一维坐标夹进「整窗可见」的合法区间。
 * @param value 期望的左上角坐标。
 * @param start 可用区起点（含）。
 * @param span 可用区长度。
 * @param size 窗口在该方向上的尺寸。
 * @return 夹取后的坐标；可用区比窗口还窄时退化为起点。
 */
qint32 clampAxis(qint64 value, qint64 start, qint64 span, qint64 size);
/**
 * @brief 按屏幕标识找屏幕。
 * @param screens 当前屏幕列表。
 * @param name 屏幕标识。
 * @return 命中的屏幕；找不到返回 nullptr。
 */
const WidgetScreen* findScreenByName(const QList<WidgetScreen>& screens, const QString& name);
/**
 * @brief 找中心点所在的屏幕。
 * @param screens 当前屏幕列表。
 * @param center 小部件中心点（全局坐标）。
 * @return 命中的屏幕；都不包含该点返回 nullptr。
 */
const WidgetScreen* findScreenByPoint(const QList<WidgetScreen>& screens, const QPoint& center);
/**
 * @brief 读布尔字段。
 * @param object JSON 对象。
 * @param key 键名。
 * @param fallback 字段缺失或类型不符时的返回值。
 * @return 字段值或兜底值。
 */
bool readBool(const QJsonObject& object, const QString& key, bool fallback);
/**
 * @brief 判断字符能否出现在数据文件名里。
 * @param character 字符。
 * @return 允许返回 true。
 */
bool isSafeFileNameCharacter(QChar character);
/**
 * @brief 判断名字是否是 Windows 保留设备名（CON / PRN / AUX / NUL / COM1-9 / LPT1-9）。
 * @param name 文件名主干（不含扩展名）。
 * @return 是保留名返回 true。
 */
bool isReservedWindowsName(const QString& name);
/**
 * @brief 以原子替换方式写 JSON 文件。
 * @param path 目标路径。
 * @param root 要写的对象。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool writeJsonFile(const QString& path, const QJsonObject& root, QString* error);
/**
 * @brief 按配置目录推导默认数据目录。
 * @param configDirectory 配置目录。
 * @return 数据目录路径。
 */
QString defaultDataDirectoryFor(const QString& configDirectory);
/**
 * @brief 读 JSON 文件（有大小上限，超限按失败处理）。
 * @param path 文件路径。
 * @param root 成功时写入解析结果。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool readJsonFile(const QString& path, QJsonObject* root, QString* error);
/**
 * @brief 过滤并规范化实例列表：丢掉重复 id、空 id 与落在未知屏幕上的条目。
 * @param input 原始实例列表。
 * @param screens 当前屏幕列表。
 * @param source 日志里标记来源的字符串。
 * @return 规范化后的实例列表。
 */
QList<WidgetInstance> checkedInstances(const QList<WidgetInstance>& input,
                                       const QList<WidgetScreen>& screens, const char* source);
}  // namespace my_dock::widgets::detail
