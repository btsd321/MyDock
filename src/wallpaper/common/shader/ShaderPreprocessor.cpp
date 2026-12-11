/**
 * @file   ShaderPreprocessor.cpp
 * @brief  ShaderPreprocessor 实现：条件指令的栈式求值与 `#if` 表达式的递归下降求值。
 *
 * @details
 * - 表达式先做宏展开：`defined X` / `defined(X)` 换成 0 / 1，对象宏按宏体递归展开（有深度上限，
 *   自引用按未定义处理），未定义的标识符换成 0（`true` / `false` 换成 1 / 0）；函数宏出现在
 *   条件里按语法错误处理；
 * - 展开后按 C 预处理器的优先级求值，`&&` / `||` / `?:` 短路，未求值一侧的除以零不报错；
 * - 算术按 64 位补码回绕，避免有符号溢出的未定义行为；
 * - 指令行以 `\` 续行时按一条逻辑行处理，被吞掉的物理行同样输出为空行。
 */
#include <QList>
#include <QSet>
#include <array>

#include "wallpaper/common/shader/ShaderExpressionEval.hpp"
#include "wallpaper/common/shader/ShaderPreprocessor.hpp"

namespace my_dock::wallpaper::scene
{
using shaderdetail::evaluateCondition;
using shaderdetail::Macro;
using shaderdetail::MacroTable;

namespace
{
/**
 * @brief 判断字符能否作为标识符的首字符。
 * @param ch 字符。
 * @return 字母或下划线返回 true。
 */
bool isIdentStart(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

/**
 * @brief 判断字符能否出现在标识符中。
 * @param ch 字符。
 * @return 标识符允许的字符返回 true。
 */
bool isIdentChar(char ch)
{
    return isIdentStart(ch) || (ch >= '0' && ch <= '9');
}

/// 表达式（括号、一元运算与条件运算）允许的最大嵌套深度。
constexpr qint32 kMaxExpressionDepth = 64;

/// 宏展开允许的最大嵌套深度。
constexpr qint32 kMaxMacroDepth = 16;

/// 一条条件表达式展开后允许的最多记号数。
constexpr qsizetype kMaxExpressionTokens = 4096;

/**
 * @brief 写入失败原因。
 * @param error 输出位置，可为 nullptr。
 * @param message 原因。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 去掉一行里的 `//` 与 `/* … *\/` 注释。
 * @param text 一行（或续行拼接后的逻辑行）。
 * @return 去注释后的文本；未闭合的块注释截到行尾。
 */
QByteArray stripComments(const QByteArray& text)
{
    QByteArray out;
    out.reserve(text.size());
    for (qsizetype index = 0; index < text.size(); ++index)
    {
        const char current = text.at(index);
        const char next = index + 1 < text.size() ? text.at(index + 1) : '\0';
        if (current == '/' && next == '/')
        {
            break;
        }
        if (current == '/' && next == '*')
        {
            const qsizetype end = text.indexOf("*/", index + 2);
            if (end < 0)
            {
                break;
            }
            out.append(' ');
            index = end + 1;
            continue;
        }
        out.append(current);
    }
    return out;
}

/**
 * @brief 把注释内容替换成空格，保持字节数与行数。
 * @param source 源码。
 * @return 副本：注释内容都是空格，换行符原样保留。
 * @note 跨行块注释与行尾反斜杠续行都按注释处理。指令识别只看这份副本，注释里的
 *       `#if` / `#define` 不会被当成指令，也不会因为注释里的半截指令而报错。
 */
QByteArray maskComments(const QByteArray& source)
{
    QByteArray masked = source;
    bool inBlock = false;
    for (qsizetype index = 0; index < masked.size(); ++index)
    {
        const char current = source.at(index);
        const char next = index + 1 < source.size() ? source.at(index + 1) : '\0';
        if (inBlock)
        {
            if (current == '*' && next == '/')
            {
                masked[index] = ' ';
                masked[index + 1] = ' ';
                ++index;
                inBlock = false;
            }
            else if (current != '\n')
            {
                masked[index] = ' ';
            }
            continue;
        }
        if (current == '/' && next == '/')
        {
            masked[index] = ' ';
            masked[index + 1] = ' ';
            ++index;
            // 行注释末尾的反斜杠会续到下一行，同样属于注释
            while (index + 1 < source.size())
            {
                const char inner = source.at(index + 1);
                if (inner == '\n')
                {
                    // 换行前可能是反斜杠（CRLF 文件里反斜杠与 '\n' 之间还有一个 '\r'），
                    // 越过可选的回车再看续行符，否则 CRLF 文件里的续行永远识别不到
                    qsizetype cursor = index;
                    if (source.at(cursor) == '\r' && cursor > 0)
                    {
                        --cursor;
                    }
                    if (source.at(cursor) != '\\')
                    {
                        break;
                    }
                }
                ++index;
                if (inner != '\n')
                {
                    masked[index] = ' ';
                }
            }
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
 * @brief 一层条件指令的状态。
 */
struct Frame
{
    bool parentActive{true};  ///< 外层是否生效
    bool active{false};       ///< 当前分支是否生效
    bool taken{false};        ///< 本组是否已有分支生效
    bool seenElse{false};     ///< 是否已出现 #else
};

/**
 * @brief 取指令名与其余部分。
 * @param logical 去掉前导 `#` 之后的逻辑行。
 * @param name 输出指令名。
 * @param rest 输出其余部分（已去注释、去首尾空白）。
 */
void splitDirective(const QByteArray& logical, QByteArray* name, QByteArray* rest)
{
    const QByteArray body = stripComments(logical).trimmed();
    qsizetype end = 0;
    while (end < body.size() && isIdentChar(body.at(end)))
    {
        ++end;
    }
    *name = body.left(end);
    *rest = body.mid(end).trimmed();
}

/**
 * @brief 读取 `#ifdef` / `#undef` 等指令后的宏名。
 * @param rest 指令其余部分。
 * @return 宏名；不是合法标识符返回空。
 */
QByteArray leadingIdentifier(const QByteArray& rest)
{
    if (rest.isEmpty() || !isIdentStart(rest.at(0)))
    {
        return {};
    }
    qsizetype end = 1;
    while (end < rest.size() && isIdentChar(rest.at(end)))
    {
        ++end;
    }
    return rest.left(end);
}

/**
 * @brief 处理一条 `#define`。
 * @param rest 指令其余部分。
 * @param macros 宏表。
 * @return 宏名合法返回 true。
 */
bool recordDefine(const QByteArray& rest, MacroTable* macros)
{
    const QByteArray name = leadingIdentifier(rest);
    if (name.isEmpty())
    {
        return false;
    }
    Macro macro;
    // 函数宏：宏名后紧跟左括号（中间没有空白）
    macro.functionLike = rest.size() > name.size() && rest.at(name.size()) == '(';
    macro.body = rest.mid(name.size()).trimmed();
    macros->insert(name, macro);
    return true;
}
}  // namespace

std::optional<QByteArray> preprocessConditionals(const QByteArray& source,
                                                 const QHash<QString, qint32>& defines,
                                                 QString* error)
{
    MacroTable macros;
    for (auto it = defines.constBegin(); it != defines.constEnd(); ++it)
    {
        macros.insert(it.key().toUtf8(), Macro{QByteArray::number(it.value()), false});
    }
    // 部分编辑器保存的文件带 UTF-8 BOM，不去掉会让首行指令识别不到
    const QByteArray bom(QByteArrayLiteral("\xEF\xBB\xBF"));
    const QByteArray body = source.startsWith(bom) ? source.mid(bom.size()) : source;
    // 注释先整体遮成空格：行数与字节位置不变，注释里的指令不参与求值。
    // 输出仍用原文，保留注释里的注解（WE 的 uniform 注解写在行尾注释里）。
    const QList<QByteArray> sourceLines = body.split('\n');
    const QList<QByteArray> maskedLines = maskComments(body).split('\n');
    QList<QByteArray> out;
    out.reserve(sourceLines.size());
    QList<Frame> stack;

    for (qsizetype index = 0; index < sourceLines.size(); ++index)
    {
        const bool active = stack.isEmpty() || stack.constLast().active;
        const QByteArray trimmed = maskedLines.at(index).trimmed();
        if (!trimmed.startsWith('#'))
        {
            out.append(active ? sourceLines.at(index) : QByteArray());
            continue;
        }
        // 拼出逻辑行：以反斜杠结尾的物理行与下一行相连
        const qsizetype first = index;
        QByteArray logical = trimmed.mid(1);
        while (logical.endsWith('\\') && index + 1 < maskedLines.size())
        {
            logical.chop(1);
            logical += ' ' + maskedLines.at(++index).trimmed();
        }
        const qsizetype lineNumber = first + 1;
        QByteArray name;
        QByteArray rest;
        splitDirective(logical, &name, &rest);

        bool keep = false;
        QString failure;
        if (name == "if" || name == "ifdef" || name == "ifndef")
        {
            if (stack.size() >= kMaxConditionalDepth)
            {
                failure = QStringLiteral("条件指令嵌套超过 %1 层").arg(kMaxConditionalDepth);
            }
            else
            {
                Frame frame;
                frame.parentActive = active;
                bool condition = false;
                if (active)
                {
                    if (name == "if")
                    {
                        const std::optional<qint64> value =
                            evaluateCondition(rest, macros, &failure);
                        condition = value.has_value() && *value != 0;
                    }
                    else
                    {
                        const QByteArray macro = leadingIdentifier(rest);
                        if (macro.isEmpty())
                        {
                            failure = QStringLiteral("#%1 缺少宏名").arg(QString::fromUtf8(name));
                        }
                        condition = macros.contains(macro) == (name == "ifdef");
                    }
                }
                frame.active = active && condition;
                frame.taken = frame.active;
                stack.append(frame);
            }
        }
        else if (name == "elif")
        {
            if (stack.isEmpty() || stack.constLast().seenElse)
            {
                failure = QStringLiteral("#elif 没有对应的 #if 或出现在 #else 之后");
            }
            else
            {
                Frame& frame = stack.last();
                frame.active = false;
                if (frame.parentActive && !frame.taken)
                {
                    const std::optional<qint64> value = evaluateCondition(rest, macros, &failure);
                    frame.active = value.has_value() && *value != 0;
                    frame.taken = frame.active;
                }
            }
        }
        else if (name == "else")
        {
            if (stack.isEmpty() || stack.constLast().seenElse)
            {
                failure = QStringLiteral("#else 没有对应的 #if 或重复出现");
            }
            else
            {
                Frame& frame = stack.last();
                frame.active = frame.parentActive && !frame.taken;
                frame.taken = true;
                frame.seenElse = true;
            }
        }
        else if (name == "endif")
        {
            if (stack.isEmpty())
            {
                failure = QStringLiteral("#endif 没有对应的 #if");
            }
            else
            {
                stack.removeLast();
            }
        }
        else if (active)
        {
            // #define / #undef 照常记账；其他指令（#pragma 等）原样保留。
            // `#version` 丢弃：改写后的程序由翻译器自己给出 `#version 450`，留着会重复。
            keep = name != "version";
            if (name == "define" && !recordDefine(rest, &macros))
            {
                failure = QStringLiteral("#define 缺少合法的宏名");
            }
            else if (name == "undef")
            {
                macros.remove(leadingIdentifier(rest));
            }
        }
        if (!failure.isEmpty())
        {
            setError(error, QStringLiteral("第 %1 行：%2").arg(lineNumber).arg(failure));
            return std::nullopt;
        }
        for (qsizetype line = first; line <= index; ++line)
        {
            out.append(keep ? sourceLines.at(line) : QByteArray());
        }
    }
    if (!stack.isEmpty())
    {
        setError(error, QStringLiteral("缺少 #endif（还有 %1 层未闭合）").arg(stack.size()));
        return std::nullopt;
    }
    return out.join('\n');
}
}  // namespace my_dock::wallpaper::scene
