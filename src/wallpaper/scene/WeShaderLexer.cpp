/**
 * @file   WeShaderLexer.cpp
 * @brief  WE 着色器词法工具实现。
 */
#include <QJsonDocument>
#include <algorithm>

#include "wallpaper/scene/WeShaderLexer.hpp"

namespace my_dock::wallpaper::scene::detail
{
/**
 * @brief 判断字符能否出现在标识符里。
 * @param ch 字符。
 * @return 字母、数字或下划线返回 true。
 */
bool isIdentChar(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
           ch == '_';
}
/**
 * @brief 判断文本是不是合法的标识符。
 * @param text 文本。
 * @return 非空、不以数字开头且只含标识符字符时返回 true。
 */
bool isIdentifier(const QByteArray& text)
{
    if (text.isEmpty() || (text.at(0) >= '0' && text.at(0) <= '9'))
    {
        return false;
    }
    return std::all_of(text.cbegin(), text.cend(), isIdentChar);
}
/**
 * @brief 把一行里的块注释遮成空格，行注释与行尾块注释保持原样。
 * @param line 一行源码。
 * @param inBlock 跨行块注释状态：进入时为 true 表示本行开头在块注释里，返回时更新。
 * @return 用于识别声明的文本；`//` 及其后的内容原样保留，供注解（JSON）解析使用。
 * @note 行首块注释被遮掉，所以 `/* 说明 *\/ uniform float g_Speed;` 仍能识别成声明；
 *       跨行块注释里的行整行变成空格，不会被当成声明。行尾且在同一行闭合的块注释保留，
 *       兼容 `uniform float g_X; /* {"default": 1} *\/` 这种块注释注解。
 */
QByteArray maskBlockComments(const QByteArray& line, bool* inBlock)
{
    QByteArray masked = line;
    qsizetype index = 0;
    while (index < masked.size())
    {
        const char current = line.at(index);
        const char next = index + 1 < line.size() ? line.at(index + 1) : '\0';
        if (*inBlock)
        {
            masked[index] = ' ';
            if (current == '*' && next == '/')
            {
                masked[index + 1] = ' ';
                *inBlock = false;
                index += 2;
                continue;
            }
            ++index;
            continue;
        }
        if (current == '/' && next == '/')
        {
            // 行注释及其后的内容原样保留：注解就写在行尾的行注释里
            return masked;
        }
        if (current == '/' && next == '*')
        {
            const qsizetype close = line.indexOf("*/", index + 2);
            if (close < 0)
            {
                masked[index] = ' ';
                masked[index + 1] = ' ';
                *inBlock = true;
                index += 2;
                continue;
            }
            // 同一行闭合：代码之后当注解候选保留，代码之前（行首注释）遮掉。
            // 判断看已遮过注释的 masked 前缀，连续多个行首注释都会被遮掉。
            if (masked.left(index).trimmed().isEmpty())
            {
                for (qsizetype at = index; at <= close + 1; ++at)
                {
                    masked[at] = ' ';
                }
            }
            index = close + 2;
            continue;
        }
        ++index;
    }
    return masked;
}
/**
 * @brief 把源码里所有注释遮成空格。
 * @param source 源码。
 * @return 副本；注释内容全是空格，换行符与字节数不变。
 * @note 按标识符扫描（如「是否引用了 `g_Time`」）之前先遮掉注释，注释里出现的名字不算引用。
 */
QByteArray maskComments(const QByteArray& source)
{
    QByteArray masked = source;
    bool inBlock = false;
    bool inLine = false;
    for (qsizetype index = 0; index < masked.size(); ++index)
    {
        const char current = source.at(index);
        if (current == '\n')
        {
            inLine = false;
            continue;
        }
        if (inBlock)
        {
            masked[index] = ' ';
            if (current == '*' && index + 1 < source.size() && source.at(index + 1) == '/')
            {
                masked[index + 1] = ' ';
                ++index;
                inBlock = false;
            }
            continue;
        }
        if (inLine)
        {
            masked[index] = ' ';
            continue;
        }
        const char next = index + 1 < source.size() ? source.at(index + 1) : '\0';
        if (current == '/' && next == '/')
        {
            masked[index] = ' ';
            masked[index + 1] = ' ';
            ++index;
            inLine = true;
            continue;
        }
        if (current == '/' && next == '*')
        {
            masked[index] = ' ';
            masked[index + 1] = ' ';
            ++index;
            inBlock = true;
        }
    }
    return masked;
}
/**
 * @brief 判断源码里是否出现某个完整的标识符。
 * @param source 源码。
 * @param name 标识符。
 * @return 出现且前后都不是标识符字符时返回 true。
 */
bool containsIdentifier(const QByteArray& source, const QByteArray& name)
{
    qsizetype from = 0;
    while (true)
    {
        const qsizetype at = source.indexOf(name, from);
        if (at < 0)
        {
            return false;
        }
        const qsizetype end = at + name.size();
        const bool before = at > 0 && isIdentChar(source.at(at - 1));
        const bool after = end < source.size() && isIdentChar(source.at(end));
        if (!before && !after)
        {
            return true;
        }
        from = end;
    }
}
/**
 * @brief 把源码里完整出现的某个标识符替换成另一个。
 * @param source 源码。
 * @param from 原标识符。
 * @param to 新标识符。
 * @return 替换后的源码；作为更长标识符一部分的出现不替换。
 */
QByteArray replaceIdentifier(const QByteArray& source, const QByteArray& from, const QByteArray& to)
{
    QByteArray out;
    out.reserve(source.size());
    qsizetype cursor = 0;
    while (true)
    {
        const qsizetype at = source.indexOf(from, cursor);
        if (at < 0)
        {
            out += source.mid(cursor);
            return out;
        }
        const qsizetype end = at + from.size();
        const bool before = at > 0 && isIdentChar(source.at(at - 1));
        const bool after = end < source.size() && isIdentChar(source.at(end));
        out += source.mid(cursor, at - cursor);
        out += (before || after) ? from : to;
        cursor = end;
    }
}
/**
 * @brief 解析行尾注释里的 JSON 注解。
 * @param comment `//` 之后的文本。
 * @return 注解对象；不是 JSON 对象时返回空对象。
 */
QJsonObject parseAnnotation(const QByteArray& comment)
{
    const QByteArray trimmed = comment.trimmed();
    if (!trimmed.startsWith('{'))
    {
        return {};
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(trimmed, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
    {
        return {};
    }
    return document.object();
}

}  // namespace my_dock::wallpaper::scene::detail
