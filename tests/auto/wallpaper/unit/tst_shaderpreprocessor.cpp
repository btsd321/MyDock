/**
 * @file   tst_shaderpreprocessor.cpp
 * @brief  条件编译求值单测：表达式运算、宏与 `defined`、短路、指令配对、上限与行号保持。
 *
 * @details
 * 用例只经 `preprocessConditionals()` 观察结果：
 * - 条件表达式统一包成 `#if <表达式>` 求值，断言「生效分支的行是否保留」；
 * - 失败路径断言返回 nullopt 且失败原因里带给定片段（错误文本以「第 N 行：」开头）；
 * - 行号与物理行的保持用整段输出逐字节比较，避免只看关键字漏掉错位。
 */
#include <QByteArray>
#include <QHash>
#include <QString>
#include <QTest>
#include <optional>

#include "wallpaper/common/shader/ShaderPreprocessor.hpp"

using my_dock::wallpaper::scene::kMaxConditionalDepth;
using my_dock::wallpaper::scene::preprocessConditionals;

namespace
{
/// 表达式求值与指令用例共用的宏表。
using Defines = QHash<QString, qint32>;

/// 表达式成立时生效分支里保留的行。
const QByteArray kKeptLine("kept");

/**
 * @brief 把一条表达式包进 `#if` 求值。
 * @param expression 条件表达式。
 * @param defines 预先定义的整数宏。
 * @param error 失败原因，可为 nullptr。
 * @return 条件是否成立；求值失败返回 nullopt。
 */
std::optional<bool> evaluate(const QByteArray& expression, const Defines& defines = {},
                             QString* error = nullptr)
{
    const QByteArray source = "#if " + expression + "\n" + kKeptLine + "\n#endif\n";
    const std::optional<QByteArray> result = preprocessConditionals(source, defines, error);
    if (!result.has_value())
    {
        return std::nullopt;
    }
    return result->contains(kKeptLine);
}

/**
 * @brief 断言表达式求值结果等于期望值。
 * @param expression 条件表达式。
 * @param expected 期望是否成立。
 * @param defines 预先定义的整数宏。
 */
void verifyCondition(const QByteArray& expression, bool expected, const Defines& defines = {})
{
    QString error;
    const std::optional<bool> value = evaluate(expression, defines, &error);
    QVERIFY2(
        value.has_value(),
        qPrintable(
            QStringLiteral("表达式求值失败：%1：%2").arg(QString::fromUtf8(expression), error)));
    QVERIFY2(*value == expected,
             qPrintable(QStringLiteral("表达式结果不符：%1").arg(QString::fromUtf8(expression))));
}

/**
 * @brief 断言整段源码求值失败。
 * @param source 源码。
 * @param expectedFragment 失败原因里必须出现的片段。
 * @param defines 预先定义的整数宏。
 */
void verifyFails(const QByteArray& source, const QString& expectedFragment,
                 const Defines& defines = {})
{
    QString error;
    QVERIFY2(!preprocessConditionals(source, defines, &error).has_value(),
             qPrintable(QStringLiteral("本应失败：%1").arg(QString::fromUtf8(source))));
    QVERIFY2(error.contains(expectedFragment),
             qPrintable(QStringLiteral("失败原因不符：%1").arg(error)));
}

/**
 * @brief 生成 `depth` 层嵌套的 `#if 1` / `#endif`。
 * @param depth 嵌套层数。
 * @return 源码。
 */
QByteArray nestedConditionals(qint32 depth)
{
    QByteArray source;
    for (qint32 level = 0; level < depth; ++level)
    {
        source += "#if 1\n";
    }
    source += kKeptLine + "\n";
    for (qint32 level = 0; level < depth; ++level)
    {
        source += "#endif\n";
    }
    return source;
}
}  // namespace

/**
 * @brief 条件编译求值用例。
 */
class ShaderPreprocessorTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 算术运算与优先级。
    void arithmetic_expressions();
    /// @brief 比较与位运算。
    void comparisonsAndBitwise();
    /// @brief 逻辑运算与优先级。
    void logicalOperators();
    /// @brief 一元运算。
    void unaryOperators();
    /// @brief 条件运算的右结合与短路。
    void ternaryOperator();
    /// @brief 预先定义的宏参与求值与 `#ifdef`。
    void predefinedDefines();
    /// @brief `#define` / `#undef` 在生效分支里记账。
    void defineAndUndef();
    /// @brief `defined` 的两种写法与「值为 0 也算已定义」。
    void definedOperator();
    /// @brief 未定义标识符与空宏体按 0 处理。
    void undefinedIdentifier_isZero();
    /// @brief 十进制 / 十六 / 八进制与整数后缀。
    void numericLiterals();
    /// @brief 短路分支里的除以零不报错。
    void shortCircuit_skipsDivisionByZero();
    /// @brief 真正求值的除以零报错。
    void divisionByZero_fails();
    /// @brief 表达式语法错误都失败。
    void invalidExpressions_fail();
    /// @brief 条件指令不成对或顺序错都失败。
    void pairingErrors_fail();
    /// @brief 条件指令嵌套不超过 `kMaxConditionalDepth`，超过失败。
    void nestedDepth_limit();
    /// @brief 括号嵌套超过表达式深度上限时失败。
    void expressionDepth_limit();
    /// @brief 不生效分支里的指令不记账、不求值。
    void inactiveBranches_notEvaluated();
    /// @brief 输出行与原文逐行对齐，续行吞掉的物理行同样输出空行。
    void layoutKeepsLineNumbers();
    /// @brief 生效分支里的 `#define` / `#undef` / 其他指令原样保留。
    void activeDirectives_kept();
    /// @brief 对象宏互相引用时按未定义处理，不会无限展开。
    void macroRecursion_terminates();
    /// @brief 跨行块注释里的指令不参与求值。
    void blockCommentsIgnored();
    /// @brief 文件开头的 UTF-8 BOM 不影响首行指令。
    void byteOrderMarkIgnored();
    /// @brief 宏体按记号替换，不额外加括号改变优先级。
    void macroBodyKeepsPrecedence();
    /// @brief `true` / `false` 按 1 / 0 求值。
    void trueFalseLiterals();
};

void ShaderPreprocessorTest::arithmetic_expressions()
{
    verifyCondition("1 + 2 * 3 == 7", true);
    verifyCondition("1 + 2 * 3 == 9", false);
    verifyCondition("(1 + 2) * 3 == 9", true);
    verifyCondition("10 / 3 == 3", true);
    verifyCondition("10 % 3 == 1", true);
    verifyCondition("-3 + 5 == 2", true);
    verifyCondition("+4 == 4", true);
    verifyCondition("1 << 4 == 16", true);
    verifyCondition("0x10 >> 2 == 4", true);
    // 算术按 64 位补码回绕：最大值加 1 等于最小负数
    verifyCondition("9223372036854775807 + 1 == 0 - 9223372036854775807 - 1", true);
}

void ShaderPreprocessorTest::comparisonsAndBitwise()
{
    verifyCondition("3 > 2", true);
    verifyCondition("2 >= 2", true);
    verifyCondition("1 < 2", true);
    verifyCondition("1 <= 0", false);
    verifyCondition("2 == 2 && 2 != 3", true);
    verifyCondition("(6 & 3) == 2", true);
    verifyCondition("(6 | 1) == 7", true);
    verifyCondition("(0x0F ^ 0x03) == 0x0C", true);
    verifyCondition("(1 << 3) == 8", true);
}

void ShaderPreprocessorTest::logicalOperators()
{
    verifyCondition("1 && 1", true);
    verifyCondition("1 && 0", false);
    verifyCondition("0 || 1", true);
    verifyCondition("0 || 0", false);
    // && 的优先级高于 ||
    verifyCondition("1 && 0 || 1", true);
    verifyCondition("(1 && 0) || 0 == 0", true);
}

void ShaderPreprocessorTest::unaryOperators()
{
    verifyCondition("!0", true);
    verifyCondition("!5", false);
    verifyCondition("!!7", true);
    verifyCondition("~0 == 0 - 1", true);
    verifyCondition("~(0x0F) == (0 - 16)", true);
    // 一元运算可以连写
    verifyCondition("- -2 == 2", true);
}

void ShaderPreprocessorTest::ternaryOperator()
{
    verifyCondition("1 ? 2 : 3", true);
    verifyCondition("0 ? 2 : 0", false);
    verifyCondition("0 ? 2 : 4 == 4", true);
    // 右结合：`0 ? 1 : 0 ? 1 : 2` 的内层是 `0 ? 1 : 2`，结果为 2
    verifyCondition("0 ? 1 : 0 ? 1 : 2", true);
    verifyCondition("1 ? 0 : 1", false);
}

void ShaderPreprocessorTest::predefinedDefines()
{
    const Defines defines{{QStringLiteral("COMBO"), 3}, {QStringLiteral("OFF"), 0}};
    verifyCondition("COMBO == 3", true, defines);
    verifyCondition("OFF == 0", true, defines);
    // 值为 0 的宏同样算已定义
    verifyCondition("OFF", false, defines);

    const QByteArray source =
        "#ifdef COMBO\nkept\n#endif\n"
        "#ifndef COMBO\nkept\n#endif\n"
        "#ifdef MISSING\nkept\n#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, defines, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QCOMPARE(result->count(kKeptLine), qsizetype(1));
}

void ShaderPreprocessorTest::defineAndUndef()
{
    const QByteArray source =
        "#define B 5\n"
        "#if B == 5\n"
        "yes\n"
        "#endif\n"
        "#undef B\n"
        "#if B\n"
        "no\n"
        "#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(result->contains("yes"));
    QVERIFY(!result->contains("no"));
}

void ShaderPreprocessorTest::definedOperator()
{
    const QByteArray source =
        "#define A 1\n"
        "#if defined A && defined(A) && !defined(MISSING)\n"
        "kept\n"
        "#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(result->contains(kKeptLine));
}

void ShaderPreprocessorTest::undefinedIdentifier_isZero()
{
    verifyCondition("UNDEFINED_NAME == 0", true);
    verifyCondition("UNDEFINED_NAME", false);
    verifyCondition("!UNDEFINED_NAME", true);

    // 空宏体在表达式里按 0 处理
    const QByteArray source =
        "#define EMPTY\n"
        "#if EMPTY\n"
        "no\n"
        "#endif\n"
        "#if !EMPTY\n"
        "kept\n"
        "#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(!result->contains("no"));
    QVERIFY(result->contains(kKeptLine));
}

void ShaderPreprocessorTest::numericLiterals()
{
    verifyCondition("0x10 == 16", true);
    verifyCondition("010 == 8", true);
    verifyCondition("42u == 42", true);
    verifyCondition("0xFFuL == 255", true);
    verifyCondition("7UL == 7", true);
}

void ShaderPreprocessorTest::shortCircuit_skipsDivisionByZero()
{
    verifyCondition("0 && (1 / 0)", false);
    verifyCondition("1 || (1 / 0)", true);
    verifyCondition("1 ? 1 : (1 / 0)", true);
    verifyCondition("0 ? (1 / 0) : 1", true);
    verifyCondition("0 && (5 % 0)", false);
}

void ShaderPreprocessorTest::divisionByZero_fails()
{
    verifyFails("#if 1 / 0\nkept\n#endif\n", QStringLiteral("除以零"));
    verifyFails("#if 5 % 0\nkept\n#endif\n", QStringLiteral("除以零"));
    // 失败原因带行号，便于对照原文
    verifyFails("#if 1 / 0\n#endif\n", QStringLiteral("第 1 行"));
}

void ShaderPreprocessorTest::invalidExpressions_fail()
{
    verifyFails("#if\nkept\n#endif\n", QStringLiteral("条件表达式为空"));
    verifyFails("#if 1.5\nkept\n#endif\n", QStringLiteral("数字非法"));
    verifyFails("#if 1 @ 2\nkept\n#endif\n", QStringLiteral("非法字符"));
    verifyFails("#if 1 2\nkept\n#endif\n", QStringLiteral("末尾有多余内容"));
    verifyFails("#if 1 +\nkept\n#endif\n", QStringLiteral("不完整"));
    verifyFails("#if (1\nkept\n#endif\n", QStringLiteral("缺少右括号"));
    verifyFails("#if 1 ? 2\nkept\n#endif\n", QStringLiteral("缺少 :"));
    verifyFails("#if defined\nkept\n#endif\n", QStringLiteral("defined 后缺少宏名"));
    verifyFails("#if defined(A\nkept\n#endif\n", QStringLiteral("defined( 缺少右括号"));
    verifyFails("#ifdef\nkept\n#endif\n", QStringLiteral("#ifdef 缺少宏名"));
    // 函数宏出现在条件里按语法错误处理
    verifyFails("#define F(x) x\n#if F(1)\nkept\n#endif\n", QStringLiteral("不支持函数宏"));
    verifyFails("#define\nkept\n", QStringLiteral("#define 缺少合法的宏名"));
}

void ShaderPreprocessorTest::pairingErrors_fail()
{
    verifyFails("#endif\n", QStringLiteral("#endif 没有对应的 #if"));
    verifyFails("#if 1\nkept\n", QStringLiteral("缺少 #endif"));
    verifyFails("#if 0\n#else\n#else\n#endif\n", QStringLiteral("#else 没有对应的 #if 或重复出现"));
    verifyFails("#elif 1\n", QStringLiteral("#elif 没有对应的 #if 或出现在 #else 之后"));
    verifyFails("#if 0\n#else\n#elif 1\n#endif\n",
                QStringLiteral("#elif 没有对应的 #if 或出现在 #else 之后"));
}

void ShaderPreprocessorTest::nestedDepth_limit()
{
    QString error;
    const std::optional<QByteArray> allowed =
        preprocessConditionals(nestedConditionals(kMaxConditionalDepth), {}, &error);
    QVERIFY2(allowed.has_value(), qPrintable(error));
    QVERIFY(allowed->contains(kKeptLine));

    verifyFails(nestedConditionals(kMaxConditionalDepth + 1),
                QStringLiteral("条件指令嵌套超过 %1 层").arg(kMaxConditionalDepth));
}

void ShaderPreprocessorTest::expressionDepth_limit()
{
    // 括号嵌套每层加一次递归深度，超过表达式上限（64 层）即失败
    constexpr qint32 kAllowedParens = 64;
    QByteArray expression(static_cast<qint32>(kAllowedParens), '(');
    expression += '1';
    expression += QByteArray(static_cast<qint32>(kAllowedParens), ')');
    verifyCondition(expression + " == 1", true);

    QByteArray tooDeep(static_cast<qint32>(kAllowedParens) + 1, '(');
    tooDeep += '1';
    tooDeep += QByteArray(static_cast<qint32>(kAllowedParens) + 1, ')');
    verifyFails("#if " + tooDeep + "\nkept\n#endif\n", QStringLiteral("嵌套超过 64 层"));
}

void ShaderPreprocessorTest::inactiveBranches_notEvaluated()
{
    // 不生效分支里的 #if 不求值（否则会报除以零），#define 也不记账
    const QByteArray source =
        "#if 0\n"
        "#if 1 / 0\n"
        "hidden\n"
        "#endif\n"
        "#define HIDDEN 1\n"
        "#endif\n"
        "#if HIDDEN\n"
        "no\n"
        "#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(!result->contains("hidden"));
    QVERIFY(!result->contains("no"));
    // 条件指令行与不生效行都变成空行，行数不变
    QCOMPARE(result->split('\n').size(), source.split('\n').size());
}

void ShaderPreprocessorTest::layoutKeepsLineNumbers()
{
    QString error;
    const QByteArray plain = "line1\n#if 0\nline2\n#endif\nline3\n";
    const std::optional<QByteArray> result = preprocessConditionals(plain, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QCOMPARE(*result, QByteArray("line1\n\n\n\nline3\n"));

    // 反斜杠续行按一条逻辑行处理，被吞掉的物理行输出空行
    const QByteArray continued = "#if 1 && \\\n    1\nkept\n#endif\n";
    const std::optional<QByteArray> joined = preprocessConditionals(continued, {}, &error);
    QVERIFY2(joined.has_value(), qPrintable(error));
    QCOMPARE(*joined, QByteArray("\n\nkept\n\n"));

    // 没有结尾换行时也保持行数
    const QByteArray withoutTrailing = "a\n#if 0\nb\n#endif";
    const std::optional<QByteArray> kept = preprocessConditionals(withoutTrailing, {}, &error);
    QVERIFY2(kept.has_value(), qPrintable(error));
    QCOMPARE(*kept, QByteArray("a\n\n\n"));
}

void ShaderPreprocessorTest::activeDirectives_kept()
{
    const QByteArray source =
        "#define KEEP 7\n"
        "#undef MISSING\n"
        "#pragma once\n"
        "#if 1 // 行尾注释\n"
        "kept\n"
        "#endif\n"
        "#if 1 /* 块注释 */ && 0\n"
        "no\n"
        "#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(result->contains("#define KEEP 7\n"));
    QVERIFY(result->contains("#undef MISSING\n"));
    QVERIFY(result->contains("#pragma once\n"));
    QVERIFY(result->contains(kKeptLine));
    QVERIFY(!result->contains("no"));
    // 条件指令行本身不保留
    QVERIFY(!result->contains("#if"));
}

void ShaderPreprocessorTest::macroRecursion_terminates()
{
    const QByteArray source =
        "#define A B\n"
        "#define B A\n"
        "#if A\n"
        "no\n"
        "#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(!result->contains("no"));

    // 对象宏展开成另一层表达式
    const QByteArray chained =
        "#define X 2\n"
        "#define Y (X + 1)\n"
        "#if Y == 3\n"
        "kept\n"
        "#endif\n";
    const std::optional<QByteArray> expanded = preprocessConditionals(chained, {}, &error);
    QVERIFY2(expanded.has_value(), qPrintable(error));
    QVERIFY(expanded->contains(kKeptLine));
}

void ShaderPreprocessorTest::blockCommentsIgnored()
{
    // 块注释里的 #define 不记账、#if 不参与配对；注释本身照原样留在输出里（换成空格）
    const QByteArray source =
        "/*\n"
        "#define QUALITY 2\n"
        "#if 0\n"
        "*/\n"
        "#if QUALITY == 2\n"
        "no\n"
        "#endif\n"
        "/* 行内注释 */ kept\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(result->contains(kKeptLine));
    QVERIFY(!result->contains("no"));
    // 行数不变
    QCOMPARE(result->split('\n').size(), source.split('\n').size());
}

void ShaderPreprocessorTest::byteOrderMarkIgnored()
{
    const QByteArray source =
        QByteArray(QByteArrayLiteral("\xEF\xBB\xBF")) + "#if 1\nkept\n#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(result->contains(kKeptLine));
    QVERIFY(!result->startsWith(QByteArrayLiteral("\xEF\xBB\xBF")));

    // 首行是 #define 时同样要生效
    const QByteArray defineSource =
        QByteArray(QByteArrayLiteral("\xEF\xBB\xBF")) + "#define A 7\n#if A == 7\nkept\n#endif\n";
    const std::optional<QByteArray> defined = preprocessConditionals(defineSource, {}, &error);
    QVERIFY2(defined.has_value(), qPrintable(error));
    QVERIFY(defined->contains(kKeptLine));
}

void ShaderPreprocessorTest::macroBodyKeepsPrecedence()
{
    // 宏体按记号替换：`1 << 2` 与 `+ 1` 组合成 `1 << 3`
    const QByteArray shift = "#define A 1 << 2\n#if A + 1 == 8\nkept\n#endif\n";
    QString error;
    const std::optional<QByteArray> shifted = preprocessConditionals(shift, {}, &error);
    QVERIFY2(shifted.has_value(), qPrintable(error));
    QVERIFY(shifted->contains(kKeptLine));

    // `1 + 2` 乘 3 得 7，而不是 (1 + 2) * 3
    const QByteArray sum = "#define B 1 + 2\n#if B * 3 == 7\nkept\n#endif\n";
    const std::optional<QByteArray> summed = preprocessConditionals(sum, {}, &error);
    QVERIFY2(summed.has_value(), qPrintable(error));
    QVERIFY(summed->contains(kKeptLine));
}

void ShaderPreprocessorTest::trueFalseLiterals()
{
    const QByteArray source =
        "#define FOG true\n"
        "#if FOG\n"
        "kept\n"
        "#endif\n"
        "#if false\n"
        "no\n"
        "#endif\n";
    QString error;
    const std::optional<QByteArray> result = preprocessConditionals(source, {}, &error);
    QVERIFY2(result.has_value(), qPrintable(error));
    QVERIFY(result->contains(kKeptLine));
    QVERIFY(!result->contains("no"));
}

QTEST_GUILESS_MAIN(ShaderPreprocessorTest)
#include "tst_shaderpreprocessor.moc"
