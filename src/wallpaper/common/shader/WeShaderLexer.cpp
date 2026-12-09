/**
 * @file   WeShaderLexer.cpp
 * @brief  WE 着色器词法工具实现。
 */
#include <QHash>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

#include "wallpaper/common/shader/WeShaderLexer.hpp"

namespace my_dock::wallpaper::scene::detail
{
namespace
{
/**
 * @brief 需要与源码标识符区分的 GLSL 450 保留字集合。
 * @return 集合（首次调用时构造）。
 * @note 只收「不会作为语法出现」的词：类型名（`void` / `float` / `vec4` / `mat4` ...）、
 *       限定词（`const` / `uniform` / `in` / `out` / `layout` ...）与控制流关键字是 WE 源码
 *       本身的语法，改名会直接让着色器失效，因此不在表内。表内三类：
 *       - 规范 §3.6 里「保留给将来使用」的词（`common`、`input`、`filter`、`size_t` ...）；
 *       - §3.6 关键字里旧式 GLSL 允许当标识符、450 里才成为关键字的词（`sample`、
 *         `precise`、`atomic_uint`、`buffer`、`shared` ...）；
 *       - glslang 同样会识别成 token 的扩展词（`resource`、`vector`、`packed` ...）。
 */
const QSet<QByteArray>& reservedWords()
{
    static const QSet<QByteArray> words{
        // 450 中才成为关键字、旧式 GLSL 允许作标识符的词
        "sample", "precise", "atomic_uint", "buffer", "shared", "coherent", "volatile", "restrict",
        "readonly", "writeonly", "subroutine",
        // 规范 §3.6 保留给将来使用的词
        "common", "partition", "active", "asm", "class", "union", "enum", "typedef", "template",
        "this", "goto", "inline", "noinline", "public", "static", "extern", "external", "interface",
        "long", "short", "half", "fixed", "unsigned", "superp", "input", "output", "hvec2", "hvec3",
        "hvec4", "fvec2", "fvec3", "fvec4", "sampler3DRect", "filter", "image1D", "image2D",
        "image3D", "imageCube", "iimage1D", "iimage2D", "iimage3D", "iimageCube", "uimage1D",
        "uimage2D", "uimage3D", "uimageCube", "image1DArray", "image2DArray", "imageCubeArray",
        "iimage1DArray", "iimage2DArray", "iimageCubeArray", "uimage1DArray", "uimage2DArray",
        "uimageCubeArray", "image2DMS", "image2DMSArray", "iimage2DMS", "iimage2DMSArray",
        "uimage2DMS", "uimage2DMSArray", "imageBuffer", "iimageBuffer", "uimageBuffer", "size_t",
        // glslang 会识别成 token 的扩展词
        "packed", "resource", "resourceheap", "sampler", "samplerheap", "vector", "demote",
        "nontemporal", "coopmat", "nonprivate", "devicecoherent", "queuefamilycoherent",
        "shadercallcoherent", "subgroupcoherent", "workgroupcoherent", "__function",
        "spirv_by_reference", "spirv_decorate", "spirv_decorate_id", "spirv_decorate_string",
        "spirv_execution_mode", "spirv_execution_mode_id", "spirv_instruction", "spirv_literal",
        "spirv_storage_class", "spirv_type"};
    return words;
}
}  // namespace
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
 * @brief 把与 GLSL 450 关键字 / 保留字同名的标识符改名为 `mydock_<原名>`。
 * @param source 源码（`#include` 已展开）。
 * @return 改名后的源码；没有冲突时返回原字节。
 * @note 注释先遮成空格再扫描，注释与字符串里的内容不会被误改；新名字与源码已有标识符
 *       重名时追加下划线。
 */
QByteArray renameReservedIdentifiers(const QByteArray& source)
{
    // 注释先遮成空格（长度不变），标识符位置与原源码一一对应；注释里出现的保留字不参与改名
    const QByteArray code = maskComments(source);

    // 第一遍收集源码里已有的全部标识符：新名字不能与它们重名
    QSet<QByteArray> names;
    for (qsizetype index = 0; index < code.size();)
    {
        if (!isIdentChar(code.at(index)) || (code.at(index) >= '0' && code.at(index) <= '9'))
        {
            ++index;
            continue;
        }
        const qsizetype start = index;
        while (index < code.size() && isIdentChar(code.at(index)))
        {
            ++index;
        }
        names.insert(code.mid(start, index - start));
    }

    const QSet<QByteArray>& reserved = reservedWords();
    QHash<QByteArray, QByteArray> renames;
    for (const QByteArray& name : names)
    {
        if (!reserved.contains(name))
        {
            continue;
        }
        QByteArray replacement = QByteArrayLiteral("mydock_") + name;
        while (names.contains(replacement))
        {
            replacement += '_';
        }
        renames.insert(name, replacement);
    }
    if (renames.isEmpty())
    {
        return source;
    }

    QByteArray out;
    out.reserve(source.size() + static_cast<qsizetype>(renames.size()) * 8);
    qsizetype index = 0;
    while (index < code.size())
    {
        // 字符串内容原样复制：`#include` 已展开，剩下的字符串只可能出现在宏里
        if (code.at(index) == '"')
        {
            const qsizetype close = code.indexOf('"', index + 1);
            const qsizetype end = close < 0 ? code.size() - 1 : close;
            out += source.mid(index, end - index + 1);
            index = end + 1;
            continue;
        }
        if (!isIdentChar(code.at(index)) || (code.at(index) >= '0' && code.at(index) <= '9'))
        {
            out += source.at(index);
            ++index;
            continue;
        }
        const qsizetype start = index;
        while (index < code.size() && isIdentChar(code.at(index)))
        {
            ++index;
        }
        const QByteArray name = code.mid(start, index - start);
        const auto replacement = renames.constFind(name);
        out += replacement != renames.constEnd() ? *replacement : name;
    }
    return out;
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
