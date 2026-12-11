/**
 * @file   ShaderExpressionParser.hpp
 * @brief  已展开条件表达式的递归下降求值器（头文件内联实现）。
 *
 * @details
 * 从 `ShaderExpressionEval.cpp` 拆出：解析器需要记号类型与运算符判定，这两样只有它自己用，
 * 因此与类放在同一个头里，避免把内部类型暴露到求值入口所在的命名空间之外。
 */
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <array>
#include <optional>

namespace my_dock::wallpaper::scene::shaderdetail
{
/// 表达式（括号、一元运算与条件运算）允许的最大嵌套深度。
inline constexpr qint32 kMaxExpressionDepth = 64;

/**
 * @brief 写错误原因。
 * @param error 输出；可为 nullptr。
 * @param message 原因。
 */
inline void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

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
 * @brief 判断记号是否是指定运算符。
 * @param token 记号。
 * @param text 运算符原文。
 * @return 是则返回 true。
 */
inline bool isOperator(const Token& token, const char* text)
{
    return token.kind == TokenKind::Operator && token.text == QByteArray(text);
}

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
}  // namespace my_dock::wallpaper::scene::shaderdetail
