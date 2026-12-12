/**
 * @file   ShaderExpressionEval.cpp
 * @brief  着色器条件表达式的记号化、宏展开与递归下降求值。
 */
#include <QList>
#include <QSet>
#include <array>

#include "wallpaper/common/shader/ShaderExpressionEval.hpp"
#include "wallpaper/common/shader/ShaderExpressionParser.hpp"

namespace my_dock::wallpaper::scene::shaderdetail
{
namespace
{
/// 宏展开允许的最大嵌套深度。
constexpr qint32 kMaxMacroDepth = 16;

/// 一条条件表达式展开后允许的最多记号数。
constexpr qsizetype kMaxExpressionTokens = 4096;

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
