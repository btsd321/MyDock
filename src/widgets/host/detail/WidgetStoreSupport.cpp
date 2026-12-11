/**
 * @file   WidgetStoreSupport.cpp
 * @brief  小部件存储的 JSON 键名、数据文件名与文件读写工具的实现。
 */
#include "widgets/host/detail/WidgetStoreSupport.hpp"

#include <QJsonArray>
#include <QLoggingCategory>
#include <QJsonValue>
#include <QStandardPaths>
#include <QtGlobal>

#include "core/ErrorReport.hpp"
#include "core/JsonFile.hpp"
#include "core/PathText.hpp"
#include "widgets/host/JsonPayloadIO.hpp"

Q_DECLARE_LOGGING_CATEGORY(lcWidgetStore)

namespace my_dock::widgets::detail
{
using my_dock::core::setError;
// ---- JSON 键名：写入与读取共用，避免同一个键名在四处各写一遍 ----

/// @brief 根部版本号键。
QString keyVersion()
{
    return QStringLiteral("version");
}

/// @brief 根部实例数组键。
QString keyInstances()
{
    return QStringLiteral("instances");
}

/// @brief 实例 id 键。
QString keyId()
{
    return QStringLiteral("id");
}

/// @brief 实例类型键（线上名称，如 `clock`）。
QString keyType()
{
    return QStringLiteral("type");
}

/// @brief 实例屏幕名键。
QString keyScreen()
{
    return QStringLiteral("screen");
}

/// @brief 实例位置键（含 `x` / `y` 的对象）。
QString keyPosition()
{
    return QStringLiteral("pos");
}

/// @brief 位置横坐标键。
QString keyX()
{
    return QStringLiteral("x");
}

/// @brief 位置纵坐标键。
QString keyY()
{
    return QStringLiteral("y");
}

/// @brief 缩放档位键。
QString keyScale()
{
    return QStringLiteral("scale");
}

/// @brief 锁定状态键。
QString keyLocked()
{
    return QStringLiteral("locked");
}

/// @brief 可见状态键。
QString keyVisible()
{
    return QStringLiteral("visible");
}

/// @brief 隔离状态键。
QString keyQuarantined()
{
    return QStringLiteral("quarantined");
}

/// @brief 设置对象键。
QString keySettings()
{
    return QStringLiteral("settings");
}

/// @brief 宿主状态文件里「正在加载的实例」键。
QString keyLoading()
{
    return QStringLiteral("loading");
}

/// @brief 数据目录名。
QString dataDirectoryName()
{
    return QStringLiteral("widget-data");
}

/// @brief 配置文件名。
QString widgetStoreFileName()
{
    return QStringLiteral("widgets.json");
}

/// @brief 宿主状态文件名。
QString hostStateFileName()
{
    return QStringLiteral("widget-host-state.json");
}

/**
 * @brief 数据文件名主干的最大长度。
 * @note id 由宿主生成（`w-3f2a`），但 `widgets.json` 可手改；截断到 64 字符既避开
 *       Windows 路径长度限制，也保证文件名不会长到无法定位。
 */

/**
 * @brief 把一维坐标夹进「整窗可见」的合法区间。
 * @param value 期望的左上角坐标。
 * @param start 可用区起点（含）。
 * @param span 可用区长度。
 * @param size 窗口在该方向上的尺寸。
 * @return 夹紧后的坐标；窗口比可用区还大时贴住起点。
 * @note 全程用 `qint64` 计算再转回 `qint32`：`widgets.json` 的坐标是手改入口，
 *       `start + span - size` 在极端值下会溢出 `int`（未定义行为）。
 */
qint32 clampAxis(qint64 value, qint64 start, qint64 span, qint64 size)
{
    const qint64 lastStart = start + span - size;
    if (lastStart <= start)
    {
        // 窗口比屏幕还大：无法整窗可见，贴住起点，至少保证标题区可见
        return static_cast<qint32>(start);
    }
    return static_cast<qint32>(qBound(start, value, lastStart));
}

/**
 * @brief 按屏幕名查找屏幕。
 * @param screens 已注入的屏幕列表。
 * @param name 屏幕名。
 * @return 命中的屏幕；找不到（屏幕已断开）返回 nullptr。
 */
const WidgetScreen* findScreenByName(const QList<WidgetScreen>& screens, const QString& name)
{
    if (name.isEmpty())
    {
        return nullptr;
    }
    for (const WidgetScreen& screen : screens)
    {
        if (screen.name == name)
        {
            return &screen;
        }
    }
    return nullptr;
}

/**
 * @brief 按窗口中心点查找所在屏幕。
 * @param screens 已注入的屏幕列表。
 * @param center 窗口中心点（逻辑像素）。
 * @return 命中的屏幕；中心点不落在任何屏幕内返回 nullptr。
 * @note 只在实例没有记录屏幕名（老配置或首次写入前的记录）时使用。
 */
const WidgetScreen* findScreenByPoint(const QList<WidgetScreen>& screens, const QPoint& center)
{
    for (const WidgetScreen& screen : screens)
    {
        if (screen.geometry.contains(center))
        {
            return &screen;
        }
    }
    return nullptr;
}

/**
 * @brief 读一个布尔字段。
 * @param object 源对象。
 * @param key 键名。
 * @param fallback 缺失或类型不符时的默认值。
 * @return 读到的布尔值。
 */
bool readBool(const QJsonObject& object, const QString& key, bool fallback)
{
    const QJsonValue value = object.value(key);
    if (!value.isBool())
    {
        return fallback;
    }
    return value.toBool();
}

/**
 * @brief 判断字符能否出现在数据文件名里。
 * @param character 待判断字符。
 * @return 属于 `[A-Za-z0-9_-]` 返回 true。
 * @note 白名单而不是黑名单：id 来自可手改的 `widgets.json`，黑名单永远漏字符。
 */
bool isSafeFileNameCharacter(QChar character)
{
    const ushort code = character.unicode();
    const bool digit = code >= static_cast<ushort>('0') && code <= static_cast<ushort>('9');
    const bool lower = code >= static_cast<ushort>('a') && code <= static_cast<ushort>('z');
    const bool upper = code >= static_cast<ushort>('A') && code <= static_cast<ushort>('Z');
    return digit || lower || upper || character == QLatin1Char('_') ||
           character == QLatin1Char('-');
}

/**
 * @brief 判断名字是否是 Windows 保留设备名。
 * @param name 不带扩展名的文件名主干。
 * @return 命中 `CON` / `PRN` / `AUX` / `NUL` / `COM1-9` / `LPT1-9`（大小写不敏感）返回 true。
 * @note Windows 对「保留名 + 任意扩展名」同样拒绝（`CON.json` 也指向控制台设备），
 *       因此必须在数据文件名这一层挡掉，否则写文件会落到设备上或直接失败。
 */
bool isReservedWindowsName(const QString& name)
{
    static const QStringList reserved{
        QStringLiteral("CON"),  QStringLiteral("PRN"),  QStringLiteral("AUX"),
        QStringLiteral("NUL"),  QStringLiteral("COM1"), QStringLiteral("COM2"),
        QStringLiteral("COM3"), QStringLiteral("COM4"), QStringLiteral("COM5"),
        QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
        QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"),
        QStringLiteral("LPT3"), QStringLiteral("LPT4"), QStringLiteral("LPT5"),
        QStringLiteral("LPT6"), QStringLiteral("LPT7"), QStringLiteral("LPT8"),
        QStringLiteral("LPT9")};
    return reserved.contains(name.toUpper());
}

/**
 * @brief 原子写一个 JSON 对象到指定路径（按需创建父目录）。
 * @param path 目标文件绝对路径。
 * @param root 待写入对象。
 * @param error 可选错误输出。
 * @return 成功返回 true。
 */
bool writeJsonFile(const QString& path, const QJsonObject& root, QString* error)
{
    return writeJsonPayload(path, QJsonDocument(root).toJson(QJsonDocument::Indented), error);
}

/**
 * @brief 取配置目录下的数据目录路径。
 * @param configDirectory `widgets.json` 所在目录。
 * @return `<configDirectory>/widget-data` 的绝对路径。
 */
QString defaultDataDirectoryFor(const QString& configDirectory)
{
    return QDir(configDirectory).absoluteFilePath(dataDirectoryName());
}

/**
 * @brief 读一个 JSON 对象文件。
 * @param path 目标文件绝对路径。
 * @param error 可选错误输出；文件不存在不算错误，`root` 保持空对象。
 * @return 文件不存在返回 true；打不开、读取失败、超限或解析失败返回 false，error 里写明原因。
 * @note 打开、限额、读取、解析都交给 `core::readJsonObjectFile()`，本函数只把状态翻成
 *       这里的错误文案；上限是 `kWidgetStoreFileMaxBytes`（1 MiB），与单实例数据文件的
 *       `kWidgetStorageMaxBytes` 是两套配额。
 */
bool readJsonFile(const QString& path, QJsonObject* root, QString* error)
{
    if (root == nullptr)
    {
        setError(error, QStringLiteral("内部错误：输出参数为空"));
        return false;
    }
    *root = QJsonObject();

    const core::JsonFileResult read = core::readJsonObjectFile(path, kWidgetStoreFileMaxBytes);
    switch (read.status)
    {
        case core::JsonFileStatus::Ok:
            break;
        case core::JsonFileStatus::Missing:
            return true;
        case core::JsonFileStatus::OpenFailed:
            setError(error, QStringLiteral("无法打开文件：%1").arg(core::toUserPath(path)));
            return false;
        case core::JsonFileStatus::ReadFailed:
            setError(error, QStringLiteral("无法读取文件：%1").arg(core::toUserPath(path)));
            return false;
        case core::JsonFileStatus::TooLarge:
            setError(error, QStringLiteral("文件超过读取上限（%1 字节）：%2")
                                .arg(kWidgetStoreFileMaxBytes)
                                .arg(core::toUserPath(path)));
            return false;
        case core::JsonFileStatus::ParseFailed:
            setError(error, QStringLiteral("JSON 解析失败：%1（%2，偏移 %3）")
                                .arg(core::toUserPath(path), read.detail)
                                .arg(read.offset));
            return false;
        case core::JsonFileStatus::NotObject:
            setError(error, QStringLiteral("JSON 根节点不是对象：%1").arg(core::toUserPath(path)));
            return false;
    }

    *root = read.object;
    return true;
}

/**
 * @brief 归一化并过滤一批实例：id 去空白、空 id 丢弃、重复 id 只保留第一条。
 * @param input 候选实例列表。
 * @param screens 已注入的屏幕信息。
 * @param source 日志里标识来源（`widgets.json` / `setInstances`）。
 * @return 可直接放进内存列表的实例。
 * @note `load()` 与 `setInstances()` 共用它，保证「批量设置后保存 → 下次启动」不会缩水。
 */
QList<WidgetInstance> checkedInstances(const QList<WidgetInstance>& input,
                                       const QList<WidgetScreen>& screens, const char* source)
{
    QList<WidgetInstance> result;
    result.reserve(input.size());
    QStringList seenIds;
    qsizetype droppedBlank = 0;
    for (const WidgetInstance& candidate : input)
    {
        const WidgetInstance normalized = WidgetStore::normalizedInstance(candidate, screens);
        if (normalized.id.isEmpty())
        {
            droppedBlank += 1;
            continue;
        }
        if (seenIds.contains(normalized.id))
        {
            qCWarning(lcWidgetStore) << source << "drops duplicated instance id:" << normalized.id;
            continue;
        }
        seenIds.append(normalized.id);
        result.append(normalized);
    }
    if (droppedBlank > 0)
    {
        qCWarning(lcWidgetStore) << source << "drops" << droppedBlank
                                 << "instance(s) with an empty id";
    }
    return result;
}
}  // namespace my_dock::widgets::detail
