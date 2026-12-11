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
#include "widgets/host/JsonPayloadIO.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/detail/WidgetStoreSupport.hpp"

Q_LOGGING_CATEGORY(lcWidgetStore, "mydock.widgets.store")

namespace my_dock::widgets
{
using detail::checkedInstances;
using detail::clampAxis;
using detail::dataDirectoryName;
using detail::defaultDataDirectoryFor;
using detail::findScreenByName;
using detail::findScreenByPoint;
using detail::hostStateFileName;
using detail::isReservedWindowsName;
using detail::isSafeFileNameCharacter;
using detail::keyId;
using detail::keyInstances;
using detail::keyLoading;
using detail::keyLocked;
using detail::keyPosition;
using detail::keyQuarantined;
using detail::keyScale;
using detail::keyScreen;
using detail::keySettings;
using detail::keyType;
using detail::keyVersion;
using detail::keyVisible;
using detail::keyX;
using detail::keyY;
using detail::kMaxDataFileNameLength;
using detail::readBool;
using detail::readJsonFile;
using detail::widgetStoreFileName;
using detail::writeJsonFile;
using my_dock::core::setError;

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
