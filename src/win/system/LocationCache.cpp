/**
 * @file   LocationCache.cpp
 * @brief  定位缓存 `location-cache.json` 的读写实现（读 → 改一个键 → 原子写回）。
 *
 * @details
 * - JSON 键名集中在匿名命名空间，读写成对出现，避免同一个键名在两处各写一遍；
 * - 读取时先判文件大小上限，再解析 JSON；任何一步失败都当作「没有缓存」，
 *   只记 warning，不把错误抛给调用方；
 * - 写入用 `QSaveFile` 原子替换；某个键的值为「无」时删除该键，而不是写 null，
 *   这样文件里不会残留语义模糊的空字段。
 *
 * @note 日志分类固定 `mydock.location`，只在读写失败与丢弃脏数据时打日志。
 */
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtGlobal>
#include <utility>

#include "core/JsonFile.hpp"
#include "win/system/LocationCache.hpp"

Q_LOGGING_CATEGORY(lcLocationCache, "mydock.location")

namespace my_dock::win
{
namespace
{
// ---- JSON 键名：保存与读取共用 ----

/// @brief 根部版本号键。
QString keyVersion()
{
    return QStringLiteral("version");
}

/// @brief 定位结果对象键。
QString keyLocation()
{
    return QStringLiteral("location");
}

/// @brief 定位许可键。
QString keyConsent()
{
    return QStringLiteral("locationConsent");
}

/// @brief 定位结果里的纬度键。
QString keyLatitude()
{
    return QStringLiteral("lat");
}

/// @brief 定位结果里的经度键。
QString keyLongitude()
{
    return QStringLiteral("lon");
}

/// @brief 定位结果里的地名键。
QString keyPlace()
{
    return QStringLiteral("place");
}

/// @brief 定位结果里的来源键。
QString keySource()
{
    return QStringLiteral("source");
}

/// @brief 定位结果里的抓取时刻键（UTC 秒）。
QString keyFetchedAt()
{
    return QStringLiteral("fetchedAt");
}

/// @brief 许可 `granted` 的落盘原文。
QString consentGrantedText()
{
    return QStringLiteral("granted");
}

/// @brief 许可 `denied` 的落盘原文（契约 §8 明确要求的字面量）。
QString consentDeniedText()
{
    return QStringLiteral("denied");
}

/// @brief 缓存文件名；与 `widgets.json` 同目录（契约 §5）。
QString cacheFileName()
{
    return QStringLiteral("location-cache.json");
}

/**
 * @brief 取许可的落盘字符串。
 * @param consent 许可状态。
 * @return `granted` / `denied`；`Unknown` 返回空串。
 */
QString consentText(LocationConsent consent)
{
    switch (consent)
    {
        case LocationConsent::Allowed:
            return consentGrantedText();
        case LocationConsent::Denied:
            return consentDeniedText();
        case LocationConsent::Unknown:
            return QString();
    }
    return QString();
}

/**
 * @brief 解析许可字符串。
 * @param text 落盘原文。
 * @return 解析结果；不认识的值按 `Unknown` 处理（宁可再问一次，也不把坏数据当成已授权）。
 */
LocationConsent parseConsent(QStringView text)
{
    if (text == consentGrantedText())
    {
        return LocationConsent::Allowed;
    }
    if (text == consentDeniedText())
    {
        return LocationConsent::Denied;
    }
    return LocationConsent::Unknown;
}
}  // namespace

LocationCache::LocationCache(QString filePath) : m_filePath(std::move(filePath))
{
}

QString LocationCache::defaultFilePath()
{
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (directory.isEmpty())
    {
        return QString();
    }
    return directory + QLatin1Char('/') + cacheFileName();
}

QString LocationCache::filePath() const
{
    return m_filePath;
}

QJsonObject LocationCache::readObject() const
{
    if (m_filePath.isEmpty())
    {
        return {};
    }
    const core::JsonFileResult read = core::readJsonObjectFile(m_filePath, kLocationCacheMaxBytes);
    switch (read.status)
    {
        case core::JsonFileStatus::Ok:
            break;
        case core::JsonFileStatus::Missing:
            return {};
        case core::JsonFileStatus::OpenFailed:
            qCWarning(lcLocationCache) << "无法打开定位缓存" << m_filePath << read.detail;
            return {};
        case core::JsonFileStatus::ReadFailed:
            qCWarning(lcLocationCache) << "无法读取定位缓存" << m_filePath << read.detail;
            return {};
        case core::JsonFileStatus::TooLarge:
            qCWarning(lcLocationCache) << "定位缓存大小异常，按无缓存处理" << read.size;
            return {};
        case core::JsonFileStatus::ParseFailed:
            // 空文件读不出任何 JSON 值：按大小异常记日志，不说成 JSON 损坏
            if (read.size <= 0)
            {
                qCWarning(lcLocationCache) << "定位缓存大小异常，按无缓存处理" << read.size;
                return {};
            }
            qCWarning(lcLocationCache) << "定位缓存 JSON 损坏，按无缓存处理" << read.detail;
            return {};
        case core::JsonFileStatus::NotObject:
            qCWarning(lcLocationCache) << "定位缓存根节点不是对象，按无缓存处理";
            return {};
    }
    return read.object;
}

bool LocationCache::writeObject(const QJsonObject& object) const
{
    if (m_filePath.isEmpty())
    {
        return false;
    }
    const QFileInfo info(m_filePath);
    const QString directoryPath = info.absolutePath();
    if (!QDir().mkpath(directoryPath))
    {
        qCWarning(lcLocationCache) << "无法创建定位缓存目录" << directoryPath;
        return false;
    }

    QSaveFile file(m_filePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        qCWarning(lcLocationCache) << "无法写入定位缓存" << m_filePath << file.errorString();
        return false;
    }
    const QByteArray payload = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (file.write(payload) != payload.size())
    {
        qCWarning(lcLocationCache) << "定位缓存写入不完整" << m_filePath;
        file.cancelWriting();
        return false;
    }
    if (!file.commit())
    {
        qCWarning(lcLocationCache) << "定位缓存提交失败" << m_filePath << file.errorString();
        return false;
    }
    return true;
}

bool LocationCache::loadLocation(CachedLocation* location) const
{
    CachedLocation parsed;
    const QJsonObject root = readObject();
    const QJsonValue value = root.value(keyLocation());
    if (!value.isObject())
    {
        if (location != nullptr)
        {
            *location = parsed;
        }
        return false;
    }

    const QJsonObject object = value.toObject();
    const QJsonValue latitudeValue = object.value(keyLatitude());
    const QJsonValue longitudeValue = object.value(keyLongitude());

    // 必须**是 JSON number**：`toDouble(0.0)` 对缺失字段、字符串、null 都返回 0，
    // 光做区间判断会让 (0,0) 这类脏数据混进来当有效坐标。
    if (!latitudeValue.isDouble() || !longitudeValue.isDouble())
    {
        qCWarning(lcLocationCache) << "定位缓存缺少数字型经纬度，按无缓存处理";
        if (location != nullptr)
        {
            *location = parsed;
        }
        return false;
    }

    parsed.latitude = latitudeValue.toDouble();
    parsed.longitude = longitudeValue.toDouble();
    parsed.fetchedAtSecs = static_cast<qint64>(object.value(keyFetchedAt()).toDouble(0.0));
    parsed.place = object.value(keyPlace()).toString();
    parseLocationSource(object.value(keySource()).toString(), &parsed.source);

    // 再用区间与「非 (0,0)」两道检查兜住越界值：(0,0) 是缺字段/默认值的典型残留，
    // 真实地点几乎不落在零度零度交点（几内亚湾外海），因此一律当作坏数据丢弃。
    const bool zeroIsland = parsed.latitude == 0.0 && parsed.longitude == 0.0;
    parsed.valid = isValidCoordinate(parsed.latitude, parsed.longitude) && !zeroIsland &&
                   parsed.fetchedAtSecs > 0;
    if (!parsed.valid)
    {
        qCWarning(lcLocationCache) << "定位缓存的坐标或时间戳不合法，按无缓存处理";
    }
    if (location != nullptr)
    {
        *location = parsed;
    }
    return parsed.valid;
}

bool LocationCache::loadConsent(LocationConsent* consent) const
{
    LocationConsent parsed = LocationConsent::Unknown;
    bool found = false;
    const QJsonObject root = readObject();
    const QJsonValue value = root.value(keyConsent());
    if (value.isString())
    {
        parsed = parseConsent(value.toString());
        // 不认识的值当作「没有记录」：宁可再问一次，也不把坏数据当成已授权。
        found = parsed != LocationConsent::Unknown;
    }
    if (consent != nullptr)
    {
        *consent = parsed;
    }
    return found;
}

bool LocationCache::saveLocation(const CachedLocation& location) const
{
    QJsonObject root = readObject();
    root.insert(keyVersion(), kLocationCacheVersion);
    // 写路径与读路径同一套判据：读会拒绝的条目（越界、缺字段留下的 (0,0)）不能写进去，
    // 否则文件里躺着的就是一条自己都不认的「有效」缓存。
    const bool zeroIsland = location.latitude == 0.0 && location.longitude == 0.0;
    if (location.valid && isValidCoordinate(location.latitude, location.longitude) && !zeroIsland)
    {
        QJsonObject entry;
        entry.insert(keyLatitude(), location.latitude);
        entry.insert(keyLongitude(), location.longitude);
        entry.insert(keyPlace(), location.place);
        entry.insert(keySource(), locationSourceName(location.source));
        // 时间戳缺失时补「现在」：宁可缓存从此刻开始计时，也不要写一个永远不过期的 0。
        const qint64 fetchedAtSecs = location.fetchedAtSecs > 0
                                         ? location.fetchedAtSecs
                                         : QDateTime::currentSecsSinceEpoch();
        entry.insert(keyFetchedAt(), static_cast<qreal>(fetchedAtSecs));
        root.insert(keyLocation(), entry);
    }
    else
    {
        if (location.valid)
        {
            qCWarning(lcLocationCache) << "拒绝写入非法定位坐标，按清除处理";
        }
        root.remove(keyLocation());
    }
    return writeObject(root);
}

bool LocationCache::saveConsent(LocationConsent consent) const
{
    QJsonObject root = readObject();
    root.insert(keyVersion(), kLocationCacheVersion);
    if (consent == LocationConsent::Unknown)
    {
        root.remove(keyConsent());
    }
    else
    {
        root.insert(keyConsent(), consentText(consent));
    }
    return writeObject(root);
}
}  // namespace my_dock::win
