/**
 * @file   ShaderExpressionEval.cpp
 * @brief  着色器条件表达式的记号化、宏展开与递归下降求值。
 */
#include "wallpaper/common/shader/ShaderExpressionEval.hpp"

#include <QList>
#include <QSet>
#include <array>

namespace my_dock::wallpaper::scene::shaderdetail
{
namespace
{
/**
 * @brief 写错误原因。
 * @param error 输出；可为 nullptr。
 * @param message 原因。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/// 表达式（括号、一元运算与条件运算）允许的最大嵌套深度。
constexpr qint32 kMaxExpressionDepth = 64;

/// 宏展开允许的最大嵌套深度。
constexpr qint32 kMaxMacroDepth = 16;

/// 一条条件表达式展开后允许的最多记号数。
constexpr qsizetype kMaxExpressionTokens = 4096;

/**
 * @brief 表达式记号种类。
 */
enum class TokenKind : qint32
{
    Number = 0,      ///< 整数字面量
    Identifier = 1,  ///< 标识符
    Operator = 2     ///< 运算符或括号
};

/**
 * @brief 表达式记号。
 */
struct Token
{
    TokenKind kind{TokenKind::Number};  ///< 种类
    QByteArray text;                    ///< 原文（标识符 / 运算符）
    qint64 value{0};                    ///< 数值（仅 Number）
};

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
 * @brief 判断字符能否出现在标识符里。
 * @param ch 字符。
 * @return 字母、数字或下划线返回 true。
 */
bool isIdentChar(char ch)
{
    return isIdentStart(ch) || (ch >= '0' && ch <= '9');
}
/**
 * @brief 把表达式文本切成记号。
 * @param text 表达式。
 * @param tokens 输出记号。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；出现浮点数、非法字符或数字格式错误时返回 false。
 */
bool tokenize(const QByteArray& text, QList<Token>* tokens, QString* error)
{
    static const QList<QByteArray> kTwoChar{"&&", "||", "==", "!=", "<=", ">=", "<<", ">>"};
    const QByteArray kSingle("()!~*/%+-<>&^|?:");
    qsizetype index = 0;
    while (index < text.size())
    {
        if (tokens->size() > kMaxExpressionTokens)
        {
            setError(error, QStringLiteral("条件表达式超过 %1 个记号").arg(kMaxExpressionTokens));
            return false;
        }
        const char current = text.at(index);
        if (current == ' ' || current == '\t' || current == '\r' || current == '\n')
        {
            ++index;
            continue;
        }
        if (current >= '0' && current <= '9')
        {
            qsizetype end = index;
            while (end < text.size() && (isIdentChar(text.at(end)) || text.at(end) == '.'))
            {
                ++end;
            }
            QByteArray literal = text.mid(index, end - index);
            // 去掉整数后缀 u / l（任意大小写与组合）
            while (!literal.isEmpty() && (literal.endsWith('u') || literal.endsWith('U') ||
                                          literal.endsWith('l') || literal.endsWith('L')))
            {
                literal.chop(1);
            }
            bool ok = false;
            qint64 value = 0;
            if (literal.startsWith("0x") || literal.startsWith("0X"))
            {
                value = static_cast<qint64>(literal.mid(2).toULongLong(&ok, 16));
            }
            else if (literal.size() > 1 && literal.startsWith('0'))
            {
                value = static_cast<qint64>(literal.mid(1).toULongLong(&ok, 8));
            }
            else
            {
                value = static_cast<qint64>(literal.toULongLong(&ok, 10));
            }
            if (!ok)
            {
                setError(error, QStringLiteral("条件表达式里的数字非法：%1")
                                    .arg(QString::fromUtf8(text.mid(index, end - index))));
                return false;
            }
            tokens->append({TokenKind::Number, {}, value});
            index = end;
            continue;
        }
        if (isIdentStart(current))
        {
            qsizetype end = index;
            while (end < text.size() && isIdentChar(text.at(end)))
            {
                ++end;
            }
            tokens->append({TokenKind::Identifier, text.mid(index, end - index), 0});
            index = end;
            continue;
        }
        const QByteArray pair = text.mid(index, 2);
        if (kTwoChar.contains(pair))
        {
            tokens->append({TokenKind::Operator, pair, 0});
            index += 2;
            continue;
        }
        if (kSingle.contains(current))
        {
            tokens->append({TokenKind::Operator, QByteArray(1, current), 0});
            ++index;
            continue;
        }
        setError(error, QStringLiteral("条件表达式里有非法字符：%1").arg(QLatin1Char(current)));
        return false;
    }
    return true;
}

/**
 * @brief 判断记号是否是指定运算符。
 * @param token 记号。
 * @param text 运算符原文。
 * @return 是则返回 true。
 */
bool isOperator(const Token& token, const char* text)
{
    return token.kind == TokenKind::Operator && token.text == text;
}

/**
 * @brief 宏展开：处理 `defined`、对象宏与未定义标识符。
 */
class MacroExpander final
{
public:
    /**
     * @brief 构造。
     * @param macros 当前宏表。
     */
    explicit MacroExpander(const MacroTable& macros) : m_macros(macros)
    {
    }

    /**
     * @brief 展开一组记号。
     * @param input 原始记号。
     * @param depth 当前展开深度。
     * @param output 输出记号（只含数字与运算符）。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool expand(const QList<Token>& input, qint32 depth, QList<Token>* output, QString* error)
    {
        if (depth > kMaxMacroDepth)
        {
            setError(error, QStringLiteral("条件表达式的宏展开超过 %1 层").arg(kMaxMacroDepth));
            return false;
        }
        for (qsizetype index = 0; index < input.size(); ++index)
        {
            const Token& token = input.at(index);
            if (output->size() > kMaxExpressionTokens)
            {
                setError(error,
                         QStringLiteral("条件表达式超过 %1 个记号").arg(kMaxExpressionTokens));
                return false;
            }
            if (token.kind != TokenKind::Identifier)
            {
                output->append(token);
                continue;
            }
            if (token.text == "defined")
            {
                qsizetype cursor = index + 1;
                const bool paren = cursor < input.size() && isOperator(input.at(cursor), "(");
                if (paren)
                {
                    ++cursor;
                }
                if (cursor >= input.size() || input.at(cursor).kind != TokenKind::Identifier)
                {
                    setError(error, QStringLiteral("defined 后缺少宏名"));
                    return false;
                }
                const bool defined = m_macros.contains(input.at(cursor).text);
                if (paren)
                {
                    ++cursor;
                    if (cursor >= input.size() || !isOperator(input.at(cursor), ")"))
                    {
                        setError(error, QStringLiteral("defined( 缺少右括号"));
                        return false;
                    }
                }
                output->append({TokenKind::Number, {}, defined ? 1 : 0});
                index = cursor;
                continue;
            }
            const auto found = m_macros.constFind(token.text);
            if (found == m_macros.constEnd() || m_expanding.contains(token.text))
            {
                // `true` / `false` 是预处理器里的布尔字面量，其余未定义标识符按 0
                output->append({TokenKind::Number, {}, token.text == "true" ? 1 : 0});
                continue;
            }
            if (found->functionLike)
            {
                setError(error, QStringLiteral("条件表达式不支持函数宏：%1")
                                    .arg(QString::fromUtf8(token.text)));
                return false;
            }
            QList<Token> body;
            if (!tokenize(found->body, &body, error))
            {
                return false;
            }
            if (body.isEmpty())
            {
                // 空宏体在表达式里按 0 处理（`#define X` 后 `#if X` 为假）
                output->append({TokenKind::Number, {}, 0});
                continue;
            }
            m_expanding.insert(token.text);
            // 宏体按记号原样替换：与 C 预处理器一致，不额外加括号改变运算的结合方式
            const bool ok = expand(body, depth + 1, output, error);
            m_expanding.remove(token.text);
            if (!ok)
            {
                return false;
            }
        }
        return true;
    }

private:
    const MacroTable& m_macros;    ///< 宏表（不拥有）
    QSet<QByteArray> m_expanding;  ///< 正在展开的宏（防自引用）
};

/**
 * @brief 已展开记号的递归下降求值器。
 */
class ExpressionParser final
{
public:
    /**
     * @brief 构造。
     * @param tokens 已展开的记号。
     */
    explicit ExpressionParser(const QList<Token>& tokens) : m_tokens(tokens)
    {
    }

    /**
     * @brief 求值整条表达式。
     * @param error 失败原因，可为 nullptr。
     * @return 值；语法错误或除以零返回 nullopt。
     */
    std::optional<qint64> evaluate(QString* error)
    {
        if (m_tokens.isEmpty())
        {
            setError(error, QStringLiteral("条件表达式为空"));
            return std::nullopt;
        }
        const std::optional<qint64> value = ternary(true, 0);
        if (value.has_value() && m_pos != m_tokens.size())
        {
            m_error = QStringLiteral("条件表达式末尾有多余内容");
        }
        if (!m_error.isEmpty())
        {
            setError(error, m_error);
            return std::nullopt;
        }
        return value;
    }

private:
    /**
     * @brief 当前记号是否是指定运算符；是则前进一个。
     * @param text 运算符原文。
     * @return 匹配返回 true。
     */
    bool accept(const char* text)
    {
        if (m_pos < m_tokens.size() && isOperator(m_tokens.at(m_pos), text))
        {
            ++m_pos;
            return true;
        }
        return false;
    }

    /**
     * @brief 记录语法错误。
     * @param message 原因。
     * @return 总是 nullopt。
     */
    std::optional<qint64> fail(const QString& message)
    {
        if (m_error.isEmpty())
        {
            m_error = message;
        }
        return std::nullopt;
    }

    /**
     * @brief 条件运算 `a ? b : c`（右结合）。
     * @param live 是否真正求值（短路分支里为 false）。
     * @param depth 嵌套深度。
     * @return 值。
     */
    std::optional<qint64> ternary(bool live, qint32 depth)
    {
        if (depth > kMaxExpressionDepth)
        {
            return fail(QStringLiteral("条件表达式嵌套超过 %1 层").arg(kMaxExpressionDepth));
        }
        const std::optional<qint64> condition = binary(0, live, depth);
        if (!condition.has_value() || !accept("?"))
        {
            return condition;
        }
        const bool takeFirst = *condition != 0;
        const std::optional<qint64> first = ternary(live && takeFirst, depth + 1);
        if (!first.has_value())
        {
            return std::nullopt;
        }
        if (!accept(":"))
        {
            return fail(QStringLiteral("条件运算缺少 :"));
        }
        const std::optional<qint64> second = ternary(live && !takeFirst, depth + 1);
        if (!second.has_value())
        {
            return std::nullopt;
        }
        return takeFirst ? first : second;
    }

    /**
     * @brief 二元运算的一层（0 = `||` … 9 = `* / %`）。
     * @param level 优先级层。
     * @param live 是否真正求值。
     * @param depth 嵌套深度。
     * @return 值。
     */
    std::optional<qint64> binary(qint32 level, bool live, qint32 depth)
    {
        static const std::array<QList<QByteArray>, 10> kLevels{
            QList<QByteArray>{"||"},
            QList<QByteArray>{"&&"},
            QList<QByteArray>{"|"},
            QList<QByteArray>{"^"},
            QList<QByteArray>{"&"},
            QList<QByteArray>{"==", "!="},
            QList<QByteArray>{"<", "<=", ">", ">="},
            QList<QByteArray>{"<<", ">>"},
            QList<QByteArray>{"+", "-"},
            QList<QByteArray>{"*", "/", "%"}};
        if (level >= static_cast<qint32>(kLevels.size()))
        {
            return unary(live, depth);
        }
        std::optional<qint64> lhs = binary(level + 1, live, depth);
        while (lhs.has_value() && m_pos < m_tokens.size() &&
               m_tokens.at(m_pos).kind == TokenKind::Operator &&
               kLevels.at(static_cast<size_t>(level)).contains(m_tokens.at(m_pos).text))
        {
            const QByteArray op = m_tokens.at(m_pos++).text;
            // 短路：`a || b` 在 a 为真、`a && b` 在 a 为假时不求值 b
            bool rhsLive = live;
            if (op == "||")
            {
                rhsLive = live && *lhs == 0;
            }
            else if (op == "&&")
            {
                rhsLive = live && *lhs != 0;
            }
            const std::optional<qint64> rhs = binary(level + 1, rhsLive, depth);
            if (!rhs.has_value())
            {
                return std::nullopt;
            }
            lhs = apply(op, *lhs, *rhs, rhsLive);
        }
        return lhs;
    }

    /**
     * @brief 计算一个二元运算。
     * @param op 运算符。
     * @param lhs 左值。
     * @param rhs 右值。
     * @param live 是否真正求值（false 时除以零不报错，结果按 0）。
     * @return 结果；真正求值时除以零返回 nullopt。
     */
    std::optional<qint64> apply(const QByteArray& op, qint64 lhs, qint64 rhs, bool live)
    {
        const quint64 ul = static_cast<quint64>(lhs);
        const quint64 ur = static_cast<quint64>(rhs);
        if (op == "/" || op == "%")
        {
            if (rhs == 0)
            {
                return live ? fail(QStringLiteral("条件表达式除以零")) : std::optional<qint64>(0);
            }
            if (rhs == -1)
            {
                // 避免 INT64_MIN / -1 溢出：按补码取反
                return op == "/" ? static_cast<qint64>(0U - ul) : 0;
            }
            return op == "/" ? lhs / rhs : lhs % rhs;
        }
        if (op == "||")
        {
            return (lhs != 0 || rhs != 0) ? 1 : 0;
        }
        if (op == "&&")
        {
            return (lhs != 0 && rhs != 0) ? 1 : 0;
        }
        if (op == "|")
        {
            return static_cast<qint64>(ul | ur);
        }
        if (op == "^")
        {
            return static_cast<qint64>(ul ^ ur);
        }
        if (op == "&")
        {
            return static_cast<qint64>(ul & ur);
        }
        if (op == "==")
        {
            return lhs == rhs ? 1 : 0;
        }
        if (op == "!=")
        {
            return lhs != rhs ? 1 : 0;
        }
        if (op == "<")
        {
            return lhs < rhs ? 1 : 0;
        }
        if (op == "<=")
        {
            return lhs <= rhs ? 1 : 0;
        }
        if (op == ">")
        {
            return lhs > rhs ? 1 : 0;
        }
        if (op == ">=")
        {
            return lhs >= rhs ? 1 : 0;
        }
        if (op == "<<")
        {
            return static_cast<qint64>(ul << (ur & 63U));
        }
        if (op == ">>")
        {
            return lhs >> (ur & 63U);
        }
        if (op == "+")
        {
            return static_cast<qint64>(ul + ur);
        }
        if (op == "-")
        {
            return static_cast<qint64>(ul - ur);
        }
        return static_cast<qint64>(ul * ur);
    }

    /**
     * @brief 一元运算 `! ~ - +`。
     * @param live 是否真正求值。
     * @param depth 嵌套深度。
     * @return 值。
     */
    std::optional<qint64> unary(bool live, qint32 depth)
    {
        if (depth > kMaxExpressionDepth)
        {
            return fail(QStringLiteral("条件表达式嵌套超过 %1 层").arg(kMaxExpressionDepth));
        }
        for (const char* op : {"!", "~", "-", "+"})
        {
            if (accept(op))
            {
                const std::optional<qint64> value = unary(live, depth + 1);
                if (!value.has_value())
                {
                    return std::nullopt;
                }
                const QByteArray name(op);
                if (name == "!")
                {
                    return *value == 0 ? 1 : 0;
                }
                if (name == "~")
                {
                    return static_cast<qint64>(~static_cast<quint64>(*value));
                }
                if (name == "-")
                {
                    return static_cast<qint64>(0U - static_cast<quint64>(*value));
                }
                return value;
            }
        }
        return primary(live, depth);
    }

    /**
     * @brief 基本项：数字或括号表达式。
     * @param live 是否真正求值。
     * @param depth 嵌套深度。
     * @return 值。
     */
    std::optional<qint64> primary(bool live, qint32 depth)
    {
        if (m_pos >= m_tokens.size())
        {
            return fail(QStringLiteral("条件表达式不完整"));
        }
        const Token& token = m_tokens.at(m_pos);
        if (token.kind == TokenKind::Number)
        {
            ++m_pos;
            return token.value;
        }
        if (accept("("))
        {
            const std::optional<qint64> value = ternary(live, depth + 1);
            if (!value.has_value())
            {
                return std::nullopt;
            }
            if (!accept(")"))
            {
                return fail(QStringLiteral("条件表达式缺少右括号"));
            }
            return value;
        }
        return fail(
            QStringLiteral("条件表达式里出现意外的记号：%1").arg(QString::fromUtf8(token.text)));
    }

    const QList<Token>& m_tokens;  ///< 记号（不拥有）
    qsizetype m_pos{0};            ///< 当前位置
    QString m_error;               ///< 第一个语法错误
};
}  // namespace

/**
 * @brief 求值一条条件表达式。
 * @param text 表达式文本（已去注释）。
 * @param macros 当前宏表。
 * @param error 失败原因，可为 nullptr。
 * @return 值；失败返回 nullopt。
 */
std::optional<qint64> evaluateCondition(const QByteArray& text, const MacroTable& macros,
                                        QString* error)
{
    QList<Token> raw;
    if (!tokenize(text, &raw, error))
    {
        return std::nullopt;
    }
    QList<Token> expanded;
    MacroExpander expander(macros);
    if (!expander.expand(raw, 0, &expanded, error))
    {
        return std::nullopt;
    }
    ExpressionParser parser(expanded);
    return parser.evaluate(error);
}
}  // namespace my_dock::wallpaper::scene::shaderdetail
