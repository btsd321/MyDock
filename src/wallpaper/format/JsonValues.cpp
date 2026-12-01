/**
 * @file   JsonValues.cpp
 * @brief  解析层内部 JSON 取值工具的实现。
 *
 * @details 所有转换都不抛异常、不失败整份文档：转换不了就返回调用方给的默认值。
 *
 * @note
 * - 数值转整数前先判有限与范围，避免把 NaN / 超大值直接转换成 qint32（未定义行为）。
 * - 向量分量显式转成 float：QVector2D / QVector3D 的分量类型就是单精度。
 */

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStringList>
#include <QtGlobal>
#include <cmath>
#include <limits>

#include "wallpaper/format/FormatError.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/JsonValues.hpp"

namespace my_dock::wallpaper::format::detail
{
namespace
{
/// 用户属性包装最多解开的层数：防止构造的深层嵌套让解包循环走很久。
constexpr qint32 kMaxUnwrapDepth = 4;

/// 向量最多分量数（WE 最多写到四维）；多出的分量忽略。
constexpr qsizetype kMaxVectorComponents = 4;

/**
 * @brief 对象写法的向量分量键。
 * @return 按分量顺序排列的键（x、y、z、w）。
 */
const QStringList& vectorKeys()
{
    static const QStringList keys{QStringLiteral("x"), QStringLiteral("y"), QStringLiteral("z"),
                                  QStringLiteral("w")};
    return keys;
}

/**
 * @brief 把 0..1 浮点分量转成 0..255 整数通道。
 * @param component 分量。
 * @return 钳制并四舍五入后的通道值。
 */
qint32 toChannel(qreal component)
{
    const qreal clamped = qBound(0.0, component, 1.0);
    return static_cast<qint32>(std::lround(clamped * 255.0));
}

/**
 * @brief 把 WE 手写 json 里的非标准写法换成空格：双斜杠行注释、斜杠星号块注释与尾随逗号。
 * @param body 文档字节，就地修改；字符串字面量内部不动。
 * @note 只替换不删除，字节长度不变，解析器报出的偏移仍对应原文件。
 */
void blankJsonExtensions(QByteArray& body)
{
    const qsizetype size = body.size();
    qsizetype pendingComma = -1;  // 最近一个逗号的位置；其后紧跟 } 或 ] 时是尾随逗号
    bool inString = false;
    for (qsizetype index = 0; index < size; ++index)
    {
        const char current = body.at(index);
        if (inString)
        {
            if (current == '\\')
            {
                ++index;  // 跳过被转义的字符
            }
            else if (current == '"')
            {
                inString = false;
            }
            continue;
        }
        const char next = index + 1 < size ? body.at(index + 1) : '\0';
        if (current == '/' && next == '/')
        {
            while (index < size && body.at(index) != '\n')
            {
                body[index++] = ' ';
            }
            continue;
        }
        if (current == '/' && next == '*')
        {
            // 块注释里的换行保留，便于对照行号；未闭合的注释一直清到文件末尾。
            // 先吃掉开头两个字符，避免内容以 `/` 开头（如 `/*/x*/`）时把 `/` 当成结束标记。
            body[index] = ' ';
            body[index + 1] = ' ';
            index += 2;
            while (index < size &&
                   !(body.at(index) == '*' && index + 1 < size && body.at(index + 1) == '/'))
            {
                if (body.at(index) != '\n')
                {
                    body[index] = ' ';
                }
                ++index;
            }
            if (index < size)
            {
                body[index] = ' ';
                // 未闭合的注释可能正好停在末尾，第二个字符要先确认还在范围内
                if (index + 1 < size)
                {
                    body[index + 1] = ' ';
                }
                ++index;
            }
            continue;
        }
        if (current == ' ' || current == '\t' || current == '\r' || current == '\n')
        {
            continue;
        }
        if ((current == '}' || current == ']') && pendingComma >= 0)
        {
            body[pendingComma] = ' ';
        }
        pendingComma = current == ',' ? index : -1;
        inString = current == '"';
    }
}
}  // namespace

std::optional<QJsonObject> parseJsonObject(const QByteArray& json, const QString& what,
                                           QString* error)
{
    if (json.size() > kMaxJsonDocumentBytes)
    {
        setFormatError(error, QStringLiteral("%1 过大：%2 字节").arg(what).arg(json.size()));
        return std::nullopt;
    }
    QByteArray body = json;
    // 部分编辑器保存的 json 带 UTF-8 BOM，QJsonDocument 不接受
    if (body.startsWith("\xEF\xBB\xBF"))
    {
        body.remove(0, 3);
    }
    // WE 内置资源是手写 json，带注释与尾随逗号，WE 自身能读；QJsonDocument 只接受标准 JSON
    blankJsonExtensions(body);
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError)
    {
        setFormatError(error, QStringLiteral("%1 不是有效 JSON：%2（偏移 %3）")
                                  .arg(what, parseError.errorString())
                                  .arg(parseError.offset));
        return std::nullopt;
    }
    if (!document.isObject())
    {
        setFormatError(error, QStringLiteral("%1 的根节点不是对象").arg(what));
        return std::nullopt;
    }
    return document.object();
}

QJsonValue unwrapUserValue(const QJsonValue& value)
{
    QJsonValue current = value;
    for (qint32 depth = 0; depth < kMaxUnwrapDepth && current.isObject(); ++depth)
    {
        const QJsonObject object = current.toObject();
        if (!object.contains(QStringLiteral("value")))
        {
            break;
        }
        current = object.value(QStringLiteral("value"));
    }
    return current;
}

std::optional<qreal> readNumber(const QJsonValue& value)
{
    const QJsonValue unwrapped = unwrapUserValue(value);
    qreal number = 0.0;
    if (unwrapped.isDouble())
    {
        number = unwrapped.toDouble();
    }
    else if (unwrapped.isBool())
    {
        number = unwrapped.toBool() ? 1.0 : 0.0;
    }
    else if (unwrapped.isString())
    {
        bool ok = false;
        number = unwrapped.toString().trimmed().toDouble(&ok);
        if (!ok)
        {
            return std::nullopt;
        }
    }
    else
    {
        return std::nullopt;
    }
    if (!std::isfinite(number) ||
        qAbs(number) > static_cast<qreal>(std::numeric_limits<float>::max()))
    {
        // 调用方一律按 32 位浮点使用：先在这里挡掉超出 float 范围的值，避免窄化转换的未定义行为
        return std::nullopt;
    }
    return number;
}

qreal toReal(const QJsonValue& value, qreal fallback)
{
    return readNumber(value).value_or(fallback);
}

std::optional<qint32> readInt32(const QJsonValue& value)
{
    const std::optional<qreal> number = readNumber(value);
    if (!number.has_value())
    {
        return std::nullopt;
    }
    const qreal rounded = std::round(*number);
    constexpr qreal kMin = static_cast<qreal>(std::numeric_limits<qint32>::min());
    constexpr qreal kMax = static_cast<qreal>(std::numeric_limits<qint32>::max());
    if (rounded < kMin || rounded > kMax)
    {
        return std::nullopt;
    }
    return static_cast<qint32>(rounded);
}

qint32 toInt32(const QJsonValue& value, qint32 fallback)
{
    return readInt32(value).value_or(fallback);
}

bool toBool(const QJsonValue& value, bool fallback)
{
    const QJsonValue unwrapped = unwrapUserValue(value);
    if (unwrapped.isBool())
    {
        return unwrapped.toBool();
    }
    if (unwrapped.isDouble())
    {
        return unwrapped.toDouble() != 0.0;
    }
    if (unwrapped.isString())
    {
        const QString text = unwrapped.toString().trimmed().toLower();
        if (text == QStringLiteral("true") || text == QStringLiteral("1"))
        {
            return true;
        }
        if (text == QStringLiteral("false") || text == QStringLiteral("0"))
        {
            return false;
        }
    }
    return fallback;
}

QString toText(const QJsonValue& value, const QString& fallback)
{
    const QJsonValue unwrapped = unwrapUserValue(value);
    return unwrapped.isString() ? unwrapped.toString() : fallback;
}

QList<qreal> toComponents(const QJsonValue& value)
{
    const QJsonValue unwrapped = unwrapUserValue(value);
    QList<qreal> components;
    if (unwrapped.isString())
    {
        // simplified() 把 tab、换行与连续空格都折成单个空格，再按空格拆分
        const QStringList parts =
            unwrapped.toString().simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (const QString& part : parts)
        {
            if (components.size() >= kMaxVectorComponents)
            {
                break;
            }
            bool ok = false;
            const qreal number = part.toDouble(&ok);
            if (!ok || !std::isfinite(number))
            {
                return {};
            }
            components.append(number);
        }
        return components;
    }
    if (unwrapped.isArray())
    {
        const QJsonArray array = unwrapped.toArray();
        for (const QJsonValue& element : array)
        {
            if (components.size() >= kMaxVectorComponents)
            {
                break;
            }
            const std::optional<qreal> number = readNumber(element);
            if (!number.has_value())
            {
                return {};
            }
            components.append(*number);
        }
        return components;
    }
    if (unwrapped.isObject())
    {
        const QJsonObject object = unwrapped.toObject();
        for (const QString& key : vectorKeys())
        {
            if (!object.contains(key))
            {
                break;
            }
            const std::optional<qreal> number = readNumber(object.value(key));
            if (!number.has_value())
            {
                return {};
            }
            components.append(*number);
        }
        return components;
    }
    const std::optional<qreal> scalar = readNumber(unwrapped);
    if (scalar.has_value())
    {
        components.append(*scalar);
    }
    return components;
}

QVector3D toVector3(const QJsonValue& value, const QVector3D& fallback)
{
    const QList<qreal> components = toComponents(value);
    if (components.isEmpty())
    {
        return fallback;
    }
    // 单分量广播（WE 的 scale 偶尔只写一个数）
    if (components.size() == 1)
    {
        const float component = static_cast<float>(components.at(0));
        return QVector3D(component, component, component);
    }
    QVector3D result = fallback;
    result.setX(static_cast<float>(components.at(0)));
    result.setY(static_cast<float>(components.at(1)));
    if (components.size() >= 3)
    {
        result.setZ(static_cast<float>(components.at(2)));
    }
    return result;
}

QVector2D toVector2(const QJsonValue& value, const QVector2D& fallback)
{
    const QList<qreal> components = toComponents(value);
    if (components.isEmpty())
    {
        return fallback;
    }
    if (components.size() == 1)
    {
        const float component = static_cast<float>(components.at(0));
        return QVector2D(component, component);
    }
    return QVector2D(static_cast<float>(components.at(0)), static_cast<float>(components.at(1)));
}

QColor toColor(const QJsonValue& value, const QColor& fallback)
{
    const QList<qreal> components = toComponents(value);
    if (components.size() < 3)
    {
        return fallback;
    }
    const qint32 alpha = components.size() >= 4 ? toChannel(components.at(3)) : 255;
    return QColor(toChannel(components.at(0)), toChannel(components.at(1)),
                  toChannel(components.at(2)), alpha);
}

QJsonObject withoutKeys(const QJsonObject& object, const QStringList& modeledKeys)
{
    QJsonObject rest = object;
    for (const QString& key : modeledKeys)
    {
        rest.remove(key);
    }
    return rest;
}
}  // namespace my_dock::wallpaper::format::detail
