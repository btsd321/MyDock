/**
 * @file   LaunchPadItemJson.cpp
 * @brief  用户条目的 JSON 编解码实现。
 *
 * @details
 * 读写共用同一组键名函数（返回 QStringLiteral，避免命名空间级 QString 常量），
 * 数字字段统一走 rawInt() 做取值范围保护：JSON 里的 double 直接 static_cast 到
 * qint32 在越界时是未定义行为，必须先判有限性与边界。
 *
 * @note 本文件不访问文件系统，也不改写字段语义：空 id / 空 name 原样读出来交给上层
 *       归一化，只有空 target 因为「条目没有可启动目标」而判为不可用。
 */
#include <QJsonValue>
#include <QLoggingCategory>
#include <QtGlobal>
#include <limits>

#include "launcher/LaunchPadItemJson.hpp"

Q_LOGGING_CATEGORY(lcLaunchPadItemJson, "mydock.launcher.items")

namespace my_dock::launcher
{
namespace
{
// ---- JSON 键名：读写共用，用函数返回 QStringLiteral 而不是命名空间级 QString 常量 ----
QString keyId()
{
    return QStringLiteral("id");
}

QString keyName()
{
    return QStringLiteral("name");
}

QString keyTarget()
{
    return QStringLiteral("target");
}

QString keyIconPath()
{
    return QStringLiteral("iconPath");
}

QString keyIconIndex()
{
    return QStringLiteral("iconIndex");
}

QString keyOrder()
{
    return QStringLiteral("order");
}

/**
 * @brief 写入错误描述（调用方未请求错误文本时静默忽略）。
 * @param error 可选的错误输出参数。
 * @param message 错误描述；传空串表示清空上一次的错误。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 读取 JSON 里的整数，类型不对或超出 qint32 范围时回退默认值。
 * @param object 条目对象。
 * @param key 键名。
 * @param fallback 字段缺失或类型错误时使用的默认值。
 * @return 读到的整数；越界输入按缺失处理，避免 double → qint32 的未定义行为。
 */
qint32 rawInt(const QJsonObject& object, const QString& key, qint32 fallback)
{
    const QJsonValue value = object.value(key);
    if (!value.isDouble())
    {
        if (!value.isUndefined() && !value.isNull())
        {
            qCDebug(lcLaunchPadItemJson) << "ignore non-numeric launchpad item field" << key;
        }
        return fallback;
    }
    const qreal raw = value.toDouble();
    if (!qIsFinite(raw) || raw <= std::numeric_limits<qint32>::min() ||
        raw >= std::numeric_limits<qint32>::max())
    {
        qCDebug(lcLaunchPadItemJson) << "ignore out-of-range launchpad item field" << key;
        return fallback;
    }
    return static_cast<qint32>(raw);
}

/**
 * @brief 读取 JSON 里的字符串字段，类型不对时回退空串。
 * @param object 条目对象。
 * @param key 键名。
 * @return 字段文本；缺失、null 或类型不符都返回空串。
 */
QString rawString(const QJsonObject& object, const QString& key)
{
    const QJsonValue value = object.value(key);
    if (!value.isString())
    {
        if (!value.isUndefined() && !value.isNull())
        {
            qCDebug(lcLaunchPadItemJson) << "ignore non-string launchpad item field" << key;
        }
        return QString();
    }
    return value.toString();
}
}  // namespace

QJsonObject toJson(const LaunchPadItem& item)
{
    QJsonObject object;
    object.insert(keyId(), item.id);
    object.insert(keyName(), item.name);
    object.insert(keyTarget(), item.target);
    object.insert(keyIconPath(), item.iconPath);
    object.insert(keyIconIndex(), item.iconIndex);
    object.insert(keyOrder(), item.order);
    return object;
}

std::optional<LaunchPadItem> fromJson(const QJsonObject& object, QString* error)
{
    setError(error, QString());
    LaunchPadItem item;
    item.id = rawString(object, keyId());
    item.name = rawString(object, keyName());
    item.target = rawString(object, keyTarget()).trimmed();
    item.iconPath = rawString(object, keyIconPath());
    // iconIndex 缺省 -1（跟随 target 的默认图标）；负数一律收敛成 -1，0 才是第一个图标
    item.iconIndex = rawInt(object, keyIconIndex(), -1);
    if (item.iconIndex < 0)
    {
        item.iconIndex = -1;
    }
    item.order = rawInt(object, keyOrder(), 0);

    if (item.target.isEmpty())
    {
        setError(error, QStringLiteral("条目缺少启动目标（target 为空）"));
        return std::nullopt;
    }
    return item;
}
}  // namespace my_dock::launcher
