/**
 * @file   WidgetStore.cpp
 * @brief  小部件持久化实现：`widgets.json`、`widget-data/` 与崩溃隔离标记。
 *
 * @details
 * - `WidgetInstance::toJson()` / `fromJson()` 放在本文件：实例的落盘形态与归一化规则
 *   集中在一处，宿主与测试不会各写一份字段表；
 * - `WidgetStore::load()` 的流程是「解析 → 逐条归一化 → 处理残留隔离标记」，
 *   丢弃脏数据但**不清空磁盘文件**，等下一次 `save()` 才覆盖；
 * - 屏幕拉回只用注入的 `WidgetScreen` 列表，测试因此不需要 GUI 会话。
 *
 * @note
 * - 所有 JSON 键名经匿名命名空间的函数返回 `QStringLiteral`，读写成对出现，避免键名散落。
 * - 日志分类固定 `mydock.widgets.store`；只在读写失败、丢弃脏数据这类一次性事件上打日志，
 *   不进入任何绘制路径。
 *
 * @warning `load()` 失败时不要清空调用方已经持有的实例列表：宁可保留旧数据也不要让
 *          UI 突然变空（与 `DockModel::load()` 的约定一致）。
 */
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QScreen>
#include <QStandardPaths>
#include <QStringList>
#include <QtMath>
#include <utility>

#include "core/ErrorReport.hpp"
#include "core/JsonFile.hpp"
#include "core/PathText.hpp"
#include "widgets/host/WidgetStore.hpp"

Q_LOGGING_CATEGORY(lcWidgetStore, "mydock.widgets.store")

namespace my_dock::widgets
{
using my_dock::core::setError;

namespace
{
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
constexpr qint32 kMaxDataFileNameLength = 64;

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
 * @brief 原子写一段字节到指定路径（按需创建父目录）。
 * @param path 目标文件绝对路径。
 * @param payload 已序列化的内容。
 * @param error 可选错误输出。
 * @return 成功返回 true。
 */
bool writeJsonPayload(const QString& path, const QByteArray& payload, QString* error)
{
    const QFileInfo info(path);
    if (!info.dir().exists() && !QDir().mkpath(info.absolutePath()))
    {
        setError(error,
                 QStringLiteral("无法创建目录：%1").arg(core::toUserPath(info.absolutePath())));
        return false;
    }

    // QSaveFile：写临时文件后原子替换，断电或崩溃不会留下半个 JSON
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        setError(error, QStringLiteral("无法写入文件：%1").arg(core::toUserPath(path)));
        return false;
    }
    if (file.write(payload) != payload.size())
    {
        setError(error, QStringLiteral("写入不完整：%1").arg(core::toUserPath(path)));
        file.cancelWriting();
        return false;
    }
    if (!file.commit())
    {
        setError(error, QStringLiteral("文件提交失败：%1").arg(core::toUserPath(path)));
        return false;
    }
    return true;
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
}  // namespace

qint32 normalizedScalePercent(qint32 percent)
{
    // 先夹到区间再对齐档位：越界值截断到边界档位，不回落默认值
    const qint32 clamped = qBound(kMinWidgetScale, percent, kMaxWidgetScale);
    const qint32 snapped = ((clamped + kWidgetScaleStep / 2) / kWidgetScaleStep) * kWidgetScaleStep;
    return qBound(kMinWidgetScale, snapped, kMaxWidgetScale);
}

QJsonObject normalizedWidgetSettings(WidgetType type, const QJsonObject& settings)
{
    // 经结构体的 fromJson / toJson 往返一次：缺字段补默认、类型不符取默认、未知键丢弃
    switch (type)
    {
        case WidgetType::Clock:
            return ClockSettings::fromJson(settings).toJson();
        case WidgetType::Calendar:
            return CalendarSettings::fromJson(settings).toJson();
        case WidgetType::SysMon:
            return SysMonSettings::fromJson(settings).toJson();
        case WidgetType::Spectrum:
        {
            SpectrumSettings parsed = SpectrumSettings::fromJson(settings);
            // 越界截断，不回落默认值（契约 §5 与 DockModel::normalizedSettings 口径一致）
            parsed.bands = qBound(kMinSpectrumBands, parsed.bands, kMaxSpectrumBands);
            return parsed.toJson();
        }
        case WidgetType::Weather:
        {
            WeatherSettings parsed = WeatherSettings::fromJson(settings);
            parsed.refreshMinutes =
                qBound(kMinWeatherRefreshMinutes, parsed.refreshMinutes, kMaxWeatherRefreshMinutes);
            return parsed.toJson();
        }
        case WidgetType::Battery:
            return BatterySettings::fromJson(settings).toJson();
        case WidgetType::Todo:
        case WidgetType::Notes:
            // 待办与便签没有设置项：正文在 widget-data 里，不落在 widgets.json
            return {};
        case WidgetType::Count:
            // 哨兵与非法值：没有设置可归一化。
            // 显式列 Count 而不是 default，保留 -Wswitch 对「漏掉的新变体」的告警
            break;
    }
    return {};
}

QSize scaledWidgetSize(const QSize& defaultSize, qint32 scalePercent)
{
    if (!defaultSize.isValid() || defaultSize.isEmpty())
    {
        return QSize();
    }
    const qint32 percent = normalizedScalePercent(scalePercent);
    const qreal factor = static_cast<qreal>(percent) / 100.0;
    const qint32 width = qMax<qint32>(1, qRound(static_cast<qreal>(defaultSize.width()) * factor));
    const qint32 height =
        qMax<qint32>(1, qRound(static_cast<qreal>(defaultSize.height()) * factor));
    return QSize(width, height);
}

QJsonObject WidgetInstance::toJson() const
{
    QJsonObject position;
    position.insert(keyX(), pos.x());
    position.insert(keyY(), pos.y());

    QJsonObject object;
    object.insert(keyId(), id);
    object.insert(keyType(), widgetTypeName(type));
    object.insert(keyScreen(), screen);
    object.insert(keyPosition(), position);
    object.insert(keyScale(), scale);
    object.insert(keyLocked(), locked);
    object.insert(keyVisible(), visible);
    object.insert(keyQuarantined(), quarantined);
    object.insert(keySettings(), settings);
    return object;
}

bool WidgetInstance::fromJson(const QJsonObject& object, WidgetInstance* instance)
{
    if (instance == nullptr)
    {
        return false;
    }

    // id 与 type 是实例的标识：缺失即无法恢复，整条丢弃（契约 §5）
    const QString parsedId = object.value(keyId()).toString().trimmed();
    if (parsedId.isEmpty())
    {
        return false;
    }

    WidgetType parsedType = WidgetType::Clock;
    if (!parseWidgetType(object.value(keyType()).toString(), &parsedType))
    {
        return false;
    }

    const WidgetInstance defaults;
    WidgetInstance parsed;
    parsed.id = parsedId;
    parsed.type = parsedType;
    parsed.screen = object.value(keyScreen()).toString();
    const QJsonObject position = object.value(keyPosition()).toObject();
    // 坐标来自手改 JSON：先夹到 ±kWidgetPositionLimit，后续居中与夹取都在 qint64 里算
    parsed.pos =
        QPoint(qBound(-kWidgetPositionLimit, intFromJson(position.value(keyX()), defaults.pos.x()),
                      kWidgetPositionLimit),
               qBound(-kWidgetPositionLimit, intFromJson(position.value(keyY()), defaults.pos.y()),
                      kWidgetPositionLimit));
    parsed.scale = normalizedScalePercent(intFromJson(object.value(keyScale()), defaults.scale));
    parsed.locked = readBool(object, keyLocked(), defaults.locked);
    parsed.visible = readBool(object, keyVisible(), defaults.visible);
    parsed.quarantined = readBool(object, keyQuarantined(), defaults.quarantined);
    parsed.settings = normalizedWidgetSettings(parsedType, object.value(keySettings()).toObject());

    *instance = parsed;
    return true;
}

WidgetDataStorage::WidgetDataStorage(QString filePath, qint32 debounceMs)
    : m_filePath(std::move(filePath))
{
    // 单次触发：每次 write() 重新计时，连续编辑只在最后一次之后落盘
    m_timer.setSingleShot(true);
    m_timer.setInterval(qMax<qint32>(0, debounceMs));
    // 上下文对象用 m_timer 本身：连接的生命周期与定时器一致，不需要手工 disconnect
    QObject::connect(&m_timer, &QTimer::timeout, &m_timer,
                     [this]()
                     {
                         QString error;
                         if (!flush(&error))
                         {
                             qCWarning(lcWidgetStore) << "widget data flush failed:" << error;
                         }
                     });
}

WidgetDataStorage::~WidgetDataStorage()
{
    // 兜底：正常情况下宿主卸载时会显式 flush()，这里只处理「忘了 flush」的路径
    QString error;
    if (m_dirty && !flush(&error))
    {
        qCWarning(lcWidgetStore) << "widget data lost on destroy:" << error;
    }
}

QJsonObject WidgetDataStorage::read()
{
    // 防抖窗口内磁盘还是旧内容：按「读取当前内容」的约定返回内存里的最新副本
    if (m_dirty)
    {
        return m_pending;
    }

    const core::JsonFileResult read = core::readJsonObjectFile(m_filePath, kWidgetStorageMaxBytes);
    switch (read.status)
    {
        case core::JsonFileStatus::Ok:
            break;
        case core::JsonFileStatus::Missing:
            return {};
        case core::JsonFileStatus::OpenFailed:
        case core::JsonFileStatus::ReadFailed:
            qCWarning(lcWidgetStore) << "cannot read widget data:" << m_filePath;
            return {};
        case core::JsonFileStatus::TooLarge:
            qCWarning(lcWidgetStore)
                << "widget data file exceeds limit, ignored:" << m_filePath << read.size;
            return {};
        case core::JsonFileStatus::ParseFailed:
        case core::JsonFileStatus::NotObject:
            qCWarning(lcWidgetStore) << "widget data is not valid json:" << m_filePath;
            return {};
    }
    return read.object;
}

bool WidgetDataStorage::write(const QJsonObject& data)
{
    QByteArray payload = QJsonDocument(data).toJson(QJsonDocument::Compact);
    if (payload.size() > static_cast<qsizetype>(kWidgetStorageMaxBytes))
    {
        // 拒绝而不是截断：静默丢弃内容再返回 true 会让用户的数据无声消失
        qCWarning(lcWidgetStore) << "widget data rejected, exceeds limit:" << m_filePath
                                 << payload.size() << static_cast<qint32>(kWidgetStorageMaxBytes);
        return false;
    }

    m_pending = data;
    m_payload = std::move(payload);
    m_dirty = true;
    m_timer.start();
    return true;
}

bool WidgetDataStorage::flush(QString* error)
{
    m_timer.stop();
    if (!m_dirty)
    {
        return true;
    }

    if (!writeJsonPayload(m_filePath, m_payload, error))
    {
        return false;
    }
    m_dirty = false;
    // 落盘后磁盘内容与内存副本一致：清掉副本，让后续 read() 回落到磁盘
    m_pending = QJsonObject();
    return true;
}

QString WidgetDataStorage::filePath() const
{
    return m_filePath;
}

bool WidgetDataStorage::hasPendingWrite() const
{
    return m_dirty;
}

void WidgetDataStorage::discardPendingWrite()
{
    m_timer.stop();
    m_dirty = false;
    m_pending = QJsonObject();
    m_payload.clear();
}

WidgetStore::WidgetStore(QString configDirectory, QString dataDirectory)
    : m_filePath(QDir(configDirectory).absoluteFilePath(widgetStoreFileName())),
      m_dataDirectory(QDir(dataDirectory).absolutePath()),
      m_hostStateFilePath(QDir(configDirectory).absoluteFilePath(hostStateFileName()))
{
}

WidgetStore::WidgetStore(QString configDirectory)
    : WidgetStore(QString(configDirectory), defaultDataDirectoryFor(configDirectory))
{
    // 两个实参都只读 configDirectory（不做 move）：委托构造的实参求值顺序未定义，
    // 一旦先 move 掉，数据目录就会基于空串算出来
}

QString WidgetStore::defaultConfigDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
}

QList<WidgetScreen> WidgetStore::screensFromGui()
{
    QList<WidgetScreen> screens;
    // 只在有 GUI 会话时才有意义；widgets 模块本身不 include QGuiApplication 相关头文件
    // 之外的东西，这里用 QGuiApplication::screens() 采集，主屏排第一（拉回时的落点）
    const QScreen* primary = QGuiApplication::primaryScreen();
    if (primary != nullptr)
    {
        screens.append(WidgetScreen{primary->name(), primary->availableGeometry()});
    }
    for (const QScreen* screen : QGuiApplication::screens())
    {
        if (screen == nullptr || screen == primary)
        {
            continue;
        }
        screens.append(WidgetScreen{screen->name(), screen->availableGeometry()});
    }
    return screens;
}

WidgetInstance WidgetStore::normalizedInstance(const WidgetInstance& instance,
                                               const QList<WidgetScreen>& screens)
{
    WidgetInstance result = instance;
    // id 全入口统一 trim：fromJson() 读完就 trim，若存的时候用原始 id，落盘后下次启动就对不上号
    result.id = result.id.trimmed();
    result.scale = normalizedScalePercent(result.scale);
    result.settings = normalizedWidgetSettings(result.type, result.settings);
    // 位置先夹到合理范围：手改 JSON 的极端坐标会让后面的居中计算溢出（未定义行为）
    result.pos = QPoint(qBound(-kWidgetPositionLimit, result.pos.x(), kWidgetPositionLimit),
                        qBound(-kWidgetPositionLimit, result.pos.y(), kWidgetPositionLimit));

    if (screens.isEmpty())
    {
        // 没有屏幕信息（无 GUI 单测）：无法判断断屏，位置与屏幕名原样保留
        return result;
    }

    // 断屏拉回：记录的屏幕已断开时落到主屏；没记录过屏幕时按窗口中心推断
    const QSize size = widgetWindowSize(result.type, result.scale);
    const WidgetScreen* target = findScreenByName(screens, result.screen);
    if (target == nullptr && result.screen.isEmpty())
    {
        // qint64 累加：即使 pos 与窗口尺寸都贴近上限也不会溢出
        const qint64 centerX = static_cast<qint64>(result.pos.x()) + size.width() / 2;
        const qint64 centerY = static_cast<qint64>(result.pos.y()) + size.height() / 2;
        target = findScreenByPoint(
            screens, QPoint(static_cast<qint32>(centerX), static_cast<qint32>(centerY)));
    }
    if (target == nullptr)
    {
        // 注入列表的第一项视为主屏（screensFromGui() 已把主屏排在最前）
        target = &screens.first();
    }

    const QRect area = target->geometry;
    result.screen = target->name;
    result.pos = QPoint(clampAxis(result.pos.x(), area.left(), area.width(), size.width()),
                        clampAxis(result.pos.y(), area.top(), area.height(), size.height()));
    return result;
}

QString WidgetStore::generateInstanceId(const QStringList& existing)
{
    // 形如 w-3f2a：4 位十六进制足够 65536 个实例；冲突时重试，全部冲突时退回 8 位
    for (qint32 attempt = 0; attempt < 64; ++attempt)
    {
        const quint32 value = QRandomGenerator::global()->generate() & 0xffffU;
        const QString candidate = QStringLiteral("w-%1").arg(value, 4, 16, QLatin1Char('0'));
        if (!existing.contains(candidate))
        {
            return candidate;
        }
    }
    return QStringLiteral("w-%1").arg(QRandomGenerator::global()->generate(), 8, 16,
                                      QLatin1Char('0'));
}

QString WidgetStore::filePath() const
{
    return m_filePath;
}

QString WidgetStore::dataDirectory() const
{
    return m_dataDirectory;
}

QString WidgetStore::hostStateFilePath() const
{
    return m_hostStateFilePath;
}

QString WidgetStore::dataFilePath(QStringView instanceId) const
{
    const QString fileName = dataFileName(instanceId);
    if (fileName.isEmpty())
    {
        return QString();
    }
    return QDir(m_dataDirectory).absoluteFilePath(fileName);
}

QString WidgetStore::dataFileName(QStringView instanceId)
{
    const QString raw = instanceId.toString().trimmed();
    if (raw.isEmpty())
    {
        return QString();
    }

    // 白名单清洗：路径分隔符、`.`、空格、控制字符等一律替换成下划线，杜绝写到数据目录之外
    QString stem;
    stem.reserve(qMin(raw.size(), static_cast<qsizetype>(kMaxDataFileNameLength)));
    for (const QChar character : raw)
    {
        if (stem.size() >= kMaxDataFileNameLength)
        {
            break;
        }
        stem.append(isSafeFileNameCharacter(character) ? character : QLatin1Char('_'));
    }
    if (stem.isEmpty())
    {
        return QString();
    }
    if (isReservedWindowsName(stem))
    {
        // Windows 保留设备名：+ 任意扩展名仍然是设备，前置下划线绕开
        stem.prepend(QLatin1Char('_'));
    }

    const QString fileName = stem + QStringLiteral(".json");
    if (fileName != raw + QStringLiteral(".json"))
    {
        // 只有手改过 id 才会走到这里，正常运行不会刷日志
        qCDebug(lcWidgetStore) << "sanitized widget data file name:" << raw << fileName;
    }
    return fileName;
}

void WidgetStore::setScreens(const QList<WidgetScreen>& screens)
{
    m_screens = screens;
}

bool WidgetStore::load(QString* error)
{
    // 首次运行：没有文件就是「没有实例」，不是错误，也不能因此写出一个空文件
    if (!QFileInfo::exists(m_filePath))
    {
        m_instances.clear();
        return true;
    }

    QJsonObject root;
    QString readError;
    if (!readJsonFile(m_filePath, &root, &readError))
    {
        setError(error, readError);
        qCWarning(lcWidgetStore) << "cannot load widgets.json:" << readError;
        return false;
    }

    // 结构校验：版本不认识或 instances 形状不对时直接报错，**不覆盖磁盘文件**
    const QJsonValue versionValue = root.value(keyVersion());
    if (!versionValue.isDouble() || intFromJson(versionValue, -1) != kWidgetStoreVersion)
    {
        setError(error, QStringLiteral("widgets.json 版本不受支持（期望 %1）：%2")
                            .arg(kWidgetStoreVersion)
                            .arg(core::toUserPath(m_filePath)));
        return false;
    }
    const QJsonValue instancesValue = root.value(keyInstances());
    if (!instancesValue.isArray())
    {
        setError(error, QStringLiteral("widgets.json 缺少 instances 数组：%1")
                            .arg(core::toUserPath(m_filePath)));
        return false;
    }

    const QJsonArray array = instancesValue.toArray();
    QList<WidgetInstance> candidates;
    candidates.reserve(array.size());
    for (qsizetype index = 0; index < array.size(); ++index)
    {
        const QJsonValue value = array.at(index);
        if (!value.isObject())
        {
            continue;
        }
        WidgetInstance instance;
        if (!WidgetInstance::fromJson(value.toObject(), &instance))
        {
            // 无法识别的 type 或空 id：丢弃并记录，磁盘文件在下一次 save() 时才收敛
            qCWarning(lcWidgetStore) << "dropping invalid widget instance at index" << index;
            continue;
        }
        candidates.append(instance);
    }

    // 与 setInstances() 共用同一套 id 归一化 / 去重，避免「存进去 3 条、读回来 2 条」
    m_instances = checkedInstances(candidates, m_screens, "widgets.json");

    // 崩溃隔离：上次写在 widget-host-state.json 里的「正在加载」标记说明该实例创建即崩溃
    QString quarantineError;
    const bool quarantined = quarantinePendingInstance(&quarantineError);
    if (!quarantineError.isEmpty())
    {
        setError(error, quarantineError);
    }
    if (quarantined)
    {
        // 隔离状态要落盘：契约 §4 要求被隔离的实例保留在 widgets.json 里等用户处理
        QString saveError;
        if (!save(&saveError))
        {
            qCWarning(lcWidgetStore) << "cannot persist quarantine state:" << saveError;
        }
    }
    return true;
}

bool WidgetStore::save(QString* error) const
{
    QJsonArray array;
    for (const WidgetInstance& instance : m_instances)
    {
        array.append(instance.toJson());
    }

    QJsonObject root;
    root.insert(keyVersion(), kWidgetStoreVersion);
    root.insert(keyInstances(), array);
    return writeJsonFile(m_filePath, root, error);
}

QList<WidgetInstance> WidgetStore::instances() const
{
    return m_instances;
}

void WidgetStore::setInstances(const QList<WidgetInstance>& instances)
{
    // 与 load() 同一套校验：不能出现「批量设置时 3 条，落盘后下次启动只剩 2 条」
    m_instances = checkedInstances(instances, m_screens, "setInstances");
}

bool WidgetStore::contains(QStringView instanceId) const
{
    for (const WidgetInstance& candidate : m_instances)
    {
        if (QStringView(candidate.id) == instanceId)
        {
            return true;
        }
    }
    return false;
}

WidgetInstance WidgetStore::instance(QStringView instanceId) const
{
    for (const WidgetInstance& candidate : m_instances)
    {
        if (QStringView(candidate.id) == instanceId)
        {
            return candidate;
        }
    }
    return WidgetInstance();
}

bool WidgetStore::addInstance(WidgetInstance* instance, QString* error)
{
    if (instance == nullptr)
    {
        setError(error, QStringLiteral("新增实例失败：实例为空"));
        return false;
    }

    WidgetInstance candidate = *instance;
    // 与 normalizedInstance() 一致地先 trim：否则「存原始 id、读回 trim 过的 id」会对不上
    candidate.id = candidate.id.trimmed();
    if (candidate.id.isEmpty())
    {
        QStringList existing;
        existing.reserve(m_instances.size());
        for (const WidgetInstance& current : m_instances)
        {
            existing.append(current.id);
        }
        candidate.id = generateInstanceId(existing);
    }
    if (contains(candidate.id))
    {
        setError(error, QStringLiteral("实例 id 已存在：%1").arg(candidate.id));
        return false;
    }
    if (candidate.screen.isEmpty() && !m_screens.isEmpty())
    {
        // 新实例默认落在主屏：没有记录过位置时由归一化把它夹进可见区
        candidate.screen = m_screens.first().name;
    }

    const WidgetInstance normalized = normalizedInstance(candidate, m_screens);
    m_instances.append(normalized);
    QString saveError;
    if (!save(&saveError))
    {
        m_instances.removeLast();
        setError(error, saveError);
        return false;
    }
    *instance = normalized;
    return true;
}

bool WidgetStore::updateInstance(const WidgetInstance& instance, QString* error)
{
    const QString targetId = instance.id.trimmed();
    if (targetId.isEmpty())
    {
        setError(error, QStringLiteral("更新实例失败：实例 id 为空"));
        return false;
    }
    for (qsizetype index = 0; index < m_instances.size(); ++index)
    {
        if (QStringView(m_instances.at(index).id) != QStringView(targetId))
        {
            continue;
        }
        const WidgetInstance previous = m_instances.at(index);
        m_instances[index] = normalizedInstance(instance, m_screens);
        QString saveError;
        if (!save(&saveError))
        {
            m_instances[index] = previous;
            setError(error, saveError);
            return false;
        }
        return true;
    }
    setError(error, QStringLiteral("实例不存在：%1").arg(targetId));
    return false;
}

bool WidgetStore::removeInstance(QStringView instanceId, QString* error)
{
    for (qsizetype index = 0; index < m_instances.size(); ++index)
    {
        if (QStringView(m_instances.at(index).id) != instanceId)
        {
            continue;
        }

        const WidgetInstance removed = m_instances.at(index);
        m_instances.removeAt(index);
        QString saveError;
        if (!save(&saveError))
        {
            m_instances.insert(index, removed);
            setError(error, saveError);
            return false;
        }

        // 数据文件随实例删除（契约 §5）：文件本来就不存在不算失败
        const QString dataPath = dataFilePath(removed.id);
        if (!dataPath.isEmpty() && QFileInfo::exists(dataPath) && !QFile::remove(dataPath))
        {
            qCWarning(lcWidgetStore) << "cannot remove widget data file:" << dataPath;
        }
        return true;
    }
    setError(error, QStringLiteral("实例不存在：%1").arg(instanceId));
    return false;
}

QString WidgetStore::pendingInstanceLoad() const
{
    QJsonObject root;
    QString error;
    if (!readJsonFile(m_hostStateFilePath, &root, &error))
    {
        // 状态文件损坏时按「没有残留标记」处理：隔离是兜底手段，不能因为它起不来
        qCWarning(lcWidgetStore) << "cannot read widget host state:" << error;
        return QString();
    }
    return root.value(keyLoading()).toString().trimmed();
}

bool WidgetStore::beginInstanceLoad(QStringView instanceId, QString* error)
{
    const QString id = instanceId.toString().trimmed();
    if (id.isEmpty())
    {
        setError(error, QStringLiteral("隔离标记失败：实例 id 为空"));
        return false;
    }

    QJsonObject root;
    root.insert(keyVersion(), kWidgetStoreVersion);
    root.insert(keyLoading(), id);
    return writeJsonFile(m_hostStateFilePath, root, error);
}

bool WidgetStore::endInstanceLoad(QString* error)
{
    const QFileInfo info(m_hostStateFilePath);
    if (!info.exists())
    {
        return true;
    }
    if (QFile::remove(m_hostStateFilePath))
    {
        return true;
    }
    setError(error,
             QStringLiteral("无法清除隔离标记：%1").arg(core::toUserPath(m_hostStateFilePath)));
    return false;
}

bool WidgetStore::quarantinePendingInstance(QString* error)
{
    const QString pending = pendingInstanceLoad();
    if (pending.isEmpty())
    {
        return false;
    }

    bool quarantined = false;
    for (qsizetype index = 0; index < m_instances.size(); ++index)
    {
        if (QStringView(m_instances.at(index).id) != QStringView(pending))
        {
            continue;
        }
        m_instances[index].quarantined = true;
        quarantined = true;
        break;
    }

    // 标记无论能否对上实例都清掉：否则每次启动都会再报一次同一个 id
    QString clearError;
    if (!endInstanceLoad(&clearError))
    {
        setError(error, clearError);
    }
    if (quarantined)
    {
        qCWarning(lcWidgetStore) << "widget instance quarantined after crash on load:" << pending;
    }
    else
    {
        qCInfo(lcWidgetStore) << "discarding stale loading marker for unknown instance:" << pending;
    }
    return quarantined;
}
}  // namespace my_dock::widgets
