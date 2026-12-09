/**
 * @file   tst_we_shadertranslator.cpp
 * @brief  WE 着色器方言改写单测：`#include` 展开、注解扫描、combo 求值、声明改写、std140 布局与
 *         uniform 写入。
 *
 * @details
 * 用例里的着色器都在内存里拼出来，不依赖本机的 Wallpaper Engine 资源：
 * - 改写结果的断言以文本片段为主（`layout(binding)`、uniform 块声明、包装入口），
 *   布局断言直接比对 `WeUniform` 的偏移与大小；
 * - 失败路径断言返回 nullopt 且失败原因里带给定片段；
 * - uniform 写入按字节读回，覆盖广播、矩阵列的 16 字节补齐、数组步长与整数取整。
 */
#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QTest>
#include <cstring>
#include <optional>

#include "wallpaper/common/shader/ShaderSource.hpp"
#include "wallpaper/common/shader/WeShaderTranslator.hpp"

using my_dock::wallpaper::scene::expandIncludes;
using my_dock::wallpaper::scene::IncludeResolver;
using my_dock::wallpaper::scene::kMaxIncludeDepth;
using my_dock::wallpaper::scene::kMaxShaderSourceBytes;
using my_dock::wallpaper::scene::kMaxShaderVaryings;
using my_dock::wallpaper::scene::kMaxUniformArrayLength;
using my_dock::wallpaper::scene::parseShaderValue;
using my_dock::wallpaper::scene::scanShaderAnnotations;
using my_dock::wallpaper::scene::translateWeShader;
using my_dock::wallpaper::scene::WeProgram;
using my_dock::wallpaper::scene::WeShaderAnnotations;
using my_dock::wallpaper::scene::WeUniform;
using my_dock::wallpaper::scene::WeValueType;
using my_dock::wallpaper::scene::writeWeUniform;
using my_dock::wallpaper::scene::writeWeUniformByName;

namespace
{
/// combo 取值表。
using Combos = QHash<QString, qint32>;

/**
 * @brief 只写片元输出的最小片元着色器。
 * @return 源码。
 */
QByteArray minimalFragment()
{
    return QByteArrayLiteral("void main()\n{\n    gl_FragColor = vec4(1.0);\n}\n");
}

/**
 * @brief 只写裁剪坐标的最小顶点着色器。
 * @return 源码。
 */
QByteArray minimalVertex()
{
    return QByteArrayLiteral("void main()\n{\n    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);\n}\n");
}

/**
 * @brief 从 uniform 块里读一个 float。
 * @param block 块字节。
 * @param offset 偏移。
 * @return 读到的值；越界返回 0。
 */
qreal readFloat(const QByteArray& block, qint32 offset)
{
    float value = 0.0F;
    if (offset < 0 || qint64{offset} + static_cast<qint64>(sizeof(value)) > block.size())
    {
        return 0.0;
    }
    std::memcpy(&value, block.constData() + offset, sizeof(value));
    return value;
}

/**
 * @brief 从 uniform 块里读一个 32 位整数。
 * @param block 块字节。
 * @param offset 偏移。
 * @return 读到的值；越界返回 0。
 */
qint32 readInt(const QByteArray& block, qint32 offset)
{
    qint32 value = 0;
    if (offset < 0 || qint64{offset} + static_cast<qint64>(sizeof(value)) > block.size())
    {
        return 0;
    }
    std::memcpy(&value, block.constData() + offset, sizeof(value));
    return value;
}

/**
 * @brief 按名字取 uniform 成员。
 * @param program 改写结果。
 * @param name uniform 名。
 * @return 成员；没有返回 nullptr。
 */
const WeUniform* findUniform(const WeProgram& program, const QString& name)
{
    for (const WeUniform& uniform : program.uniforms)
    {
        if (uniform.name == name)
        {
            return &uniform;
        }
    }
    return nullptr;
}

/**
 * @brief 断言改写失败。
 * @param vertex 顶点源码。
 * @param fragment 片元源码。
 * @param expectedFragment 失败原因里必须出现的片段。
 * @param combos combo 取值。
 */
void verifyTranslateFails(const QByteArray& vertex, const QByteArray& fragment,
                          const QString& expectedFragment, const Combos& combos = {})
{
    QString error;
    QVERIFY2(
        !translateWeShader(QStringLiteral("case"), vertex, fragment, combos, &error).has_value(),
        "本应失败");
    QVERIFY2(error.contains(expectedFragment),
             qPrintable(QStringLiteral("失败原因不符：%1").arg(error)));
}
}  // namespace

/**
 * @brief WE 着色器改写用例。
 */
class WeShaderTranslatorTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief `#include` 的两种写法、嵌套与逐行拼接。
    void expandIncludes_basic();
    /// @brief `#include` 缺失、超深、超长与引号不成对。
    void expandIncludes_errors();
    /// @brief 注解扫描：`[COMBO]` 默认值与采样器注解，同一条只取第一次。
    void annotations_scanned();
    /// @brief 一次完整改写：uniform 块、采样器绑定、varying / attribute 改写与包装入口。
    void translate_producesProgram();
    /// @brief combo 求值决定生效的声明：同名 uniform 在不同分支里类型不同。
    void translate_comboSelectsDeclaration();
    /// @brief 顶点阶段声明两阶段 varying 的并集，片元阶段只声明自己读的。
    void translate_varyingUnion();
    /// @brief 引用 `g_Time` 的判定只看生效代码。
    void translate_usesTime();
    /// @brief 与 GLSL 保留字同名的标识符被改名，兼容宏名不受影响。
    void translate_renamesReservedIdentifiers();
    /// @brief 各种不受支持或超限的源码都失败。
    void translate_unsupported_fails();
    /// @brief uniform 写入：广播、矩阵列补齐、数组步长、整数取整与越界忽略。
    void writeUniform_variants();
    /// @brief 矩阵数组的写入按 std140 的列补齐与元素步长排列。
    void writeUniform_matrixArray();
    /// @brief 两阶段分量数不同时按更宽的类型合并。
    void translate_promotesVectorWidth();
    /// @brief 值的分量展开：数字、布尔、字符串、数组与用户属性对象。
    void parseShaderValue_variants();
};

void WeShaderTranslatorTest::expandIncludes_basic()
{
    const QHash<QString, QByteArray> files{
        {QStringLiteral("common"), QByteArrayLiteral("float commonValue();\n")},
        {QStringLiteral("nested"), QByteArrayLiteral("#include \"common\"\nint nestedValue;\n")},
    };
    const IncludeResolver resolver = [&files](const QString& name) -> std::optional<QByteArray>
    {
        const auto found = files.constFind(name);
        if (found == files.constEnd())
        {
            return std::nullopt;
        }
        return *found;
    };

    QString error;
    const std::optional<QByteArray> expanded = expandIncludes(
        QByteArrayLiteral("#include \"nested\"\n#include <common>\nvoid f();\n"), resolver, &error);
    QVERIFY2(expanded.has_value(), qPrintable(error));
    QVERIFY(expanded->contains("float commonValue();\n"));
    QVERIFY(expanded->contains("int nestedValue;\n"));
    QVERIFY(expanded->contains("void f();\n"));
    // 展开后不留下 include 指令
    QVERIFY(!expanded->contains("#include"));

    // 引号不成对或不是 include 指令的行原样保留
    const std::optional<QByteArray> untouched =
        expandIncludes(QByteArrayLiteral("#include \"common\n#include common\n"), resolver, &error);
    QVERIFY2(untouched.has_value(), qPrintable(error));
    QVERIFY(untouched->contains("#include \"common\n"));
    QVERIFY(untouched->contains("#include common\n"));
}

void WeShaderTranslatorTest::expandIncludes_errors()
{
    /**
     * @brief 按层数生成 include 链的解析回调。
     * @param levels 链上文件数；最后一个文件是叶子。
     * @return 解析回调。
     */
    const auto chainResolver = [](qint32 levels)
    {
        QHash<QString, QByteArray> files;
        for (qint32 level = 1; level <= levels; ++level)
        {
            files.insert(QStringLiteral("l%1").arg(level),
                         level < levels
                             ? QStringLiteral("#include \"l%1\"\n").arg(level + 1).toUtf8()
                             : QByteArrayLiteral("void leaf();\n"));
        }
        return [files](const QString& name) -> std::optional<QByteArray>
        {
            const auto found = files.constFind(name);
            if (found == files.constEnd())
            {
                return std::nullopt;
            }
            return *found;
        };
    };

    QString error;
    // 根文件之外还能展开 kMaxIncludeDepth 层
    QVERIFY2(expandIncludes(QByteArrayLiteral("#include \"l1\"\n"), chainResolver(kMaxIncludeDepth),
                            &error)
                 .has_value(),
             qPrintable(error));
    QVERIFY2(!expandIncludes(QByteArrayLiteral("#include \"l1\"\n"),
                             chainResolver(kMaxIncludeDepth + 1), &error)
                  .has_value(),
             "本应因嵌套过深失败");
    QVERIFY2(error.contains("嵌套超过"), qPrintable(error));

    error.clear();
    QVERIFY(!expandIncludes(QByteArrayLiteral("#include \"missing\"\n"), chainResolver(1), &error)
                 .has_value());
    QVERIFY2(error.contains("找不到"), qPrintable(error));

    // 展开后超过源码上限
    const QByteArray huge(kMaxShaderSourceBytes + 1, 'x');
    QVERIFY(!expandIncludes(huge, chainResolver(1), &error).has_value());
    QVERIFY2(error.contains("展开后超过"), qPrintable(error));
}

void WeShaderTranslatorTest::annotations_scanned()
{
    const QByteArray vertex = QByteArrayLiteral(
        "// [COMBO] {\"combo\": \"MODE\", \"default\": \"4\"}\n"
        "// [COMBO] {\"combo\": \"MODE\", \"default\": \"9\"}\n"
        "uniform sampler2D g_Texture2; // {\"default\": \"util/mask\", \"combo\": \"MASK\"}\n"
        "uniform sampler2D g_Texture2; // {\"default\": \"util/other\", \"combo\": \"OTHER\"}\n"
        "void main()\n{\n    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);\n}\n");
    const WeShaderAnnotations annotations = scanShaderAnnotations(vertex, minimalFragment());
    // 同一条 [COMBO] 只取第一次出现的默认值
    QCOMPARE(annotations.comboDefaults.size(), 1);
    QCOMPARE(annotations.comboDefaults.value(QStringLiteral("MODE")), 4);
    QCOMPARE(annotations.samplers.size(), 1);
    QCOMPARE(annotations.samplers.value(2).defaultTexture, QStringLiteral("util/mask"));
    QCOMPARE(annotations.samplers.value(2).combo, QStringLiteral("MASK"));

    // 注解里的 JSON 无效时跳过该条；采样器本身仍记录，只是没有注解内容
    const QByteArray broken = QByteArrayLiteral(
        "// [COMBO] {\"combo\": }\n"
        "uniform sampler2D g_Texture0; // not json\n"
        "void main()\n{\n    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);\n}\n");
    const WeShaderAnnotations empty = scanShaderAnnotations(broken, minimalFragment());
    QVERIFY(empty.comboDefaults.isEmpty());
    QCOMPARE(empty.samplers.size(), 1);
    QVERIFY(empty.samplers.value(0).defaultTexture.isEmpty());
    QVERIFY(empty.samplers.value(0).combo.isEmpty());
}

void WeShaderTranslatorTest::translate_producesProgram()
{
    const QByteArray vertex = QByteArrayLiteral(
        "uniform mat4 g_ModelViewProjectionMatrix; // {\"material\": \"mvp\"}\n"
        "attribute vec3 a_Position;\n"
        "attribute vec2 a_TexCoord;\n"
        "varying vec2 v_TexCoord;\n"
        "void main()\n"
        "{\n"
        "    gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix);\n"
        "    v_TexCoord = a_TexCoord;\n"
        "}\n");
    const QByteArray fragment = QByteArrayLiteral(
        "uniform sampler2D g_Texture0; // {\"material\": \"previous\", \"default\": "
        "\"util/noflow\", \"combo\": \"HAS_TEXTURE\"}\n"
        "uniform float g_Time; // {\"material\": \"time\"}\n"
        "uniform float g_Speed; // {\"material\": \"speed\", \"default\": 1.2}\n"
        "varying vec2 v_TexCoord;\n"
        "void main()\n"
        "{\n"
        "    vec2 uv = v_TexCoord + vec2(sin(g_Time * g_Speed), 0.0);\n"
        "    gl_FragColor = texSample2D(g_Texture0, uv);\n"
        "}\n");

    QString error;
    const std::optional<WeProgram> program =
        translateWeShader(QStringLiteral("demo"), vertex, fragment,
                          Combos{{QStringLiteral("HAS_TEXTURE"), 1}}, &error);
    QVERIFY2(program.has_value(), qPrintable(error));

    // std140 布局：顶点阶段的 mat4 在前，片元阶段的 float 依次排开，块尾按 16 字节对齐
    QCOMPARE(program->uniforms.size(), 3);
    QCOMPARE(program->uniforms.at(0).name, QStringLiteral("g_ModelViewProjectionMatrix"));
    QCOMPARE(program->uniforms.at(0).type, WeValueType::Mat4);
    QCOMPARE(program->uniforms.at(0).offset, 0);
    QCOMPARE(program->uniforms.at(0).size, 64);
    QCOMPARE(program->uniforms.at(1).name, QStringLiteral("g_Time"));
    QCOMPARE(program->uniforms.at(1).offset, 64);
    QCOMPARE(program->uniforms.at(2).name, QStringLiteral("g_Speed"));
    QCOMPARE(program->uniforms.at(2).offset, 68);
    QCOMPARE(program->uniforms.at(2).materialKey, QStringLiteral("speed"));
    QCOMPARE(program->uniforms.at(2).defaults, QList<qreal>{1.2});
    QCOMPARE(program->program.uniformBlockBytes, 80);
    QCOMPARE(program->program.textureSlotCount, 1);
    QCOMPARE(program->program.uniforms.size(), 3);
    QCOMPARE(program->program.uniforms.at(2).offset, 68);
    QCOMPARE(program->program.cacheKey, QStringLiteral("demo|HAS_TEXTURE=1"));
    QVERIFY(program->usesTime);

    const QByteArray& vertexGlsl = program->program.vertexGlsl;
    QVERIFY(vertexGlsl.startsWith("#version 450\n"));
    QVERIFY(vertexGlsl.contains("#define mul(x, y) ((y) * (x))"));
    QVERIFY(vertexGlsl.contains("#define HAS_TEXTURE 1\n"));
    QVERIFY(vertexGlsl.contains("layout(std140, binding = 0) uniform WeParams"));
    QVERIFY(vertexGlsl.contains("    mat4 g_ModelViewProjectionMatrix;\n"));
    QVERIFY(vertexGlsl.contains("    float g_Time;\n"));
    QVERIFY(vertexGlsl.contains("layout(location = 0) out vec2 v_TexCoord;\n"));
    // attribute 改成全局变量，由包装入口按 gl_VertexIndex 填值
    QVERIFY(vertexGlsl.contains("vec3 a_Position;\n"));
    QVERIFY(vertexGlsl.contains("vec2 a_TexCoord;\n"));
    QVERIFY(!vertexGlsl.contains("attribute "));
    QVERIFY(vertexGlsl.contains("#define main mydock_we_main\n"));
    QVERIFY(vertexGlsl.contains("mydock_corner = mydock_corners[gl_VertexIndex]"));
    QVERIFY(vertexGlsl.contains("a_Position = vec3(mydock_clip, 0.0);\n"));
    QVERIFY(vertexGlsl.contains("a_TexCoord = mydock_corner;\n"));
    QVERIFY(vertexGlsl.contains("mydock_we_main();\n}\n"));

    const QByteArray& fragmentGlsl = program->program.fragmentGlsl;
    QVERIFY(fragmentGlsl.startsWith("#version 450\n"));
    QVERIFY(fragmentGlsl.contains("#define texSample2D texture"));
    QVERIFY(fragmentGlsl.contains("layout(binding = 1) uniform sampler2D g_Texture0;\n"));
    QVERIFY(fragmentGlsl.contains("layout(location = 0) in vec2 v_TexCoord;\n"));
    QVERIFY(fragmentGlsl.contains("layout(location = 0) out vec4 mydock_FragColor;\n"));
    QVERIFY(fragmentGlsl.contains("mydock_FragColor = texSample2D(g_Texture0, uv);"));
    QVERIFY(!fragmentGlsl.contains("gl_FragColor"));
    QVERIFY(!fragmentGlsl.contains("varying "));
    // 片元阶段没有 sampler，绑定号只出现在用的那一个
    QVERIFY(!vertexGlsl.contains("uniform sampler2D"));
}

void WeShaderTranslatorTest::translate_comboSelectsDeclaration()
{
    const QByteArray fragment = QByteArrayLiteral(
        "// [COMBO] {\"combo\": \"MODE\", \"default\": 1}\n"
        "#if MODE == 1\n"
        "uniform float g_Value; // {\"material\": \"value\"}\n"
        "#else\n"
        "uniform vec4 g_Value; // {\"material\": \"value\"}\n"
        "#endif\n"
        "void main()\n"
        "{\n"
        "    gl_FragColor = vec4(1.0);\n"
        "}\n");

    QString error;
    const std::optional<WeProgram> flat =
        translateWeShader(QStringLiteral("mode"), minimalVertex(), fragment,
                          Combos{{QStringLiteral("MODE"), 1}}, &error);
    QVERIFY2(flat.has_value(), qPrintable(error));
    QCOMPARE(flat->uniforms.size(), 1);
    QCOMPARE(flat->uniforms.at(0).type, WeValueType::Float);
    QCOMPARE(flat->program.uniformBlockBytes, 16);
    QVERIFY(flat->program.fragmentGlsl.contains("#define MODE 1\n"));
    QVERIFY(!flat->program.fragmentGlsl.contains("vec4 g_Value;"));

    const std::optional<WeProgram> wide =
        translateWeShader(QStringLiteral("mode"), minimalVertex(), fragment,
                          Combos{{QStringLiteral("MODE"), 2}}, &error);
    QVERIFY2(wide.has_value(), qPrintable(error));
    QCOMPARE(wide->uniforms.size(), 1);
    QCOMPARE(wide->uniforms.at(0).type, WeValueType::Vec4);
    QCOMPARE(wide->uniforms.at(0).size, 16);
    QVERIFY(wide->program.fragmentGlsl.contains("vec4 g_Value;"));
    QVERIFY(!wide->program.fragmentGlsl.contains("float g_Value;"));
}

void WeShaderTranslatorTest::translate_varyingUnion()
{
    const QByteArray vertex = QByteArrayLiteral(
        "attribute vec2 a_Position;\n"
        "varying vec2 v_VertexOnly;\n"
        "varying vec2 v_Shared;\n"
        "void main()\n"
        "{\n"
        "    gl_Position = vec4(a_Position, 0.0, 1.0);\n"
        "    v_VertexOnly = a_Position;\n"
        "    v_Shared = a_Position;\n"
        "}\n");
    const QByteArray fragment = QByteArrayLiteral(
        "varying vec2 v_Shared;\n"
        "void main()\n"
        "{\n"
        "    gl_FragColor = vec4(v_Shared, 0.0, 1.0);\n"
        "}\n");

    QString error;
    const std::optional<WeProgram> program =
        translateWeShader(QStringLiteral("union"), vertex, fragment, {}, &error);
    QVERIFY2(program.has_value(), qPrintable(error));
    // 顶点阶段按并集分配 location
    QVERIFY(program->program.vertexGlsl.contains("layout(location = 0) out vec2 v_VertexOnly;\n"));
    QVERIFY(program->program.vertexGlsl.contains("layout(location = 1) out vec2 v_Shared;\n"));
    // 片元阶段只声明自己读的量，location 与顶点阶段一致
    QVERIFY(program->program.fragmentGlsl.contains("layout(location = 1) in vec2 v_Shared;\n"));
    QVERIFY(!program->program.fragmentGlsl.contains("v_VertexOnly"));
}

void WeShaderTranslatorTest::translate_usesTime()
{
    QString error;
    const std::optional<WeProgram> animated = translateWeShader(
        QStringLiteral("time"), minimalVertex(),
        QByteArrayLiteral("uniform float g_Time;\nvoid main()\n{\n    gl_FragColor = "
                          "vec4(g_Time);\n}\n"),
        {}, &error);
    QVERIFY2(animated.has_value(), qPrintable(error));
    QVERIFY(animated->usesTime);

    // 名字更长的标识符不算引用
    const std::optional<WeProgram> similar = translateWeShader(
        QStringLiteral("time"), minimalVertex(),
        QByteArrayLiteral("uniform float g_TimeScale;\nvoid main()\n{\n    gl_FragColor = "
                          "vec4(g_TimeScale);\n}\n"),
        {}, &error);
    QVERIFY2(similar.has_value(), qPrintable(error));
    QVERIFY(!similar->usesTime);

    // 不生效分支里的引用不算
    const std::optional<WeProgram> inactive = translateWeShader(
        QStringLiteral("time"), minimalVertex(),
        QByteArrayLiteral("#if MODE\nuniform float g_Time;\n#endif\nvoid main()\n{\n    "
                          "gl_FragColor = vec4(1.0);\n}\n"),
        Combos{{QStringLiteral("MODE"), 0}}, &error);
    QVERIFY2(inactive.has_value(), qPrintable(error));
    QVERIFY(!inactive->usesTime);
    QVERIFY(!inactive->program.fragmentGlsl.contains("g_Time"));
}

void WeShaderTranslatorTest::translate_renamesReservedIdentifiers()
{
    // 创意工坊作品里有把 `sample` 当局部变量名的写法（pulse 效果的内置着色器就是这样）：
    // GLSL 450 里 `sample` 是插值限定符，不改名会让 glslang 直接报 unexpected SAMPLE
    const QByteArray fragment = QByteArrayLiteral(
        "uniform sampler2D g_Texture0;\n"
        "varying vec2 v_TexCoord;\n"
        "void main()\n"
        "{\n"
        "    vec4 sample = texSample2D(g_Texture0, v_TexCoord.xy);\n"
        "    vec4 filter = sample;\n"
        "    gl_FragColor = filter;\n"
        "}\n");

    QString error;
    const std::optional<WeProgram> program =
        translateWeShader(QStringLiteral("reserved"), minimalVertex(), fragment, {}, &error);
    QVERIFY2(program.has_value(), qPrintable(error));
    const QByteArray& glsl = program->program.fragmentGlsl;
    QVERIFY(glsl.contains("vec4 mydock_sample"));
    QVERIFY(glsl.contains("vec4 mydock_filter"));
    QVERIFY(!glsl.contains(QByteArrayLiteral("vec4 sample ")));
    QVERIFY(!glsl.contains(QByteArrayLiteral("vec4 filter ")));
    // WE 兼容宏名不是保留字，不能被误改
    QVERIFY(glsl.contains("texSample2D"));
}

void WeShaderTranslatorTest::translate_unsupported_fails()
{
    verifyTranslateFails(minimalVertex(),
                         QByteArrayLiteral("uniform mat2 g_M;\n") + minimalFragment(),
                         QStringLiteral("不支持的 uniform 类型"));
    verifyTranslateFails(
        minimalVertex(),
        QStringLiteral("uniform float g_A[%1];\n").arg(kMaxUniformArrayLength + 1).toUtf8() +
            minimalFragment(),
        QStringLiteral("uniform 数组长度非法"));
    verifyTranslateFails(minimalVertex(),
                         QByteArrayLiteral("uniform sampler2D g_Texture8;\n") + minimalFragment(),
                         QStringLiteral("不支持的采样器"));
    verifyTranslateFails(minimalVertex(),
                         QByteArrayLiteral("uniform samplerCube g_Texture0;\n") + minimalFragment(),
                         QStringLiteral("不支持的采样器"));
    verifyTranslateFails(minimalVertex(),
                         QByteArrayLiteral("uniform float g_A, g_B;\n") + minimalFragment(),
                         QStringLiteral("声明无法改写"));
    verifyTranslateFails(QByteArrayLiteral("uniform mat4 g_X;\n") + minimalVertex(),
                         QByteArrayLiteral("uniform float g_X;\n") + minimalFragment(),
                         QStringLiteral("uniform 在两个阶段的类型不一致"));
    verifyTranslateFails(QByteArrayLiteral("varying vec2 v_A;\n") + minimalVertex(),
                         QByteArrayLiteral("varying vec3 v_A;\n") + minimalFragment(),
                         QStringLiteral("varying 在两个阶段的类型不一致"));
    verifyTranslateFails(minimalVertex(),
                         QByteArrayLiteral("varying vec2 v_A[2];\n") + minimalFragment(),
                         QStringLiteral("不支持的 varying"));
    verifyTranslateFails(QByteArrayLiteral("attribute mat4 a_Bad;\n") + minimalVertex(),
                         minimalFragment(), QStringLiteral("不支持的顶点输入"));

    // varying 数量上限
    QByteArray manyVaryings;
    for (qint32 index = 0; index <= kMaxShaderVaryings; ++index)
    {
        manyVaryings += QStringLiteral("varying vec2 v_%1;\n").arg(index).toUtf8();
    }
    verifyTranslateFails(manyVaryings + minimalVertex(), minimalFragment(),
                         QStringLiteral("varying 超过"));

    // uniform 块上限：256 个 mat4 用满 16384 字节，再添一个就超
    verifyTranslateFails(minimalVertex(),
                         QByteArrayLiteral("uniform mat4 g_Block[256];\nuniform float g_Extra;\n") +
                             minimalFragment(),
                         QStringLiteral("uniform 块超过"));
    verifyTranslateFails(minimalVertex(), minimalFragment(),
                         QStringLiteral("combo 名不是合法标识符"),
                         Combos{{QStringLiteral("1bad"), 1}});
    // 条件编译出错时带上阶段名
    verifyTranslateFails(QByteArrayLiteral("#if 1\n") + minimalVertex(), minimalFragment(),
                         QStringLiteral(".vert 条件编译失败"));
    // 只有限定词的一行是多行声明，不能当普通代码放过
    verifyTranslateFails(QByteArrayLiteral("uniform\nvec4 g_X;\n") + minimalVertex(),
                         minimalFragment(), QStringLiteral("声明无法改写"));
    // 长度为 0 的数组按标量写进块会让随后的下标引用编不过
    verifyTranslateFails(minimalVertex(),
                         QByteArrayLiteral("uniform float g_X[0];\n") + minimalFragment(),
                         QStringLiteral("声明无法改写"));

    // 输入源码超过上限时直接失败
    QString error;
    QVERIFY(!translateWeShader(QStringLiteral("case"), QByteArray(kMaxShaderSourceBytes + 1, ' '),
                               QByteArray(), {}, &error)
                 .has_value());
    QVERIFY2(error.contains("源码超过"), qPrintable(error));
}

void WeShaderTranslatorTest::writeUniform_variants()
{
    const QByteArray fragment = QByteArrayLiteral(
        "uniform vec4 g_Color; // {\"material\": \"color\", \"default\": \"1 1 1 1\"}\n"
        "uniform mat3 g_Basis; // {\"material\": \"basis\"}\n"
        "uniform float g_Array[2]; // {\"material\": \"arr\"}\n"
        "uniform int g_Count; // {\"material\": \"count\", \"default\": 2}\n"
        "void main()\n"
        "{\n"
        "    gl_FragColor = g_Color;\n"
        "}\n");
    QString error;
    const std::optional<WeProgram> program =
        translateWeShader(QStringLiteral("write"), minimalVertex(), fragment, {}, &error);
    QVERIFY2(program.has_value(), qPrintable(error));
    QCOMPARE(program->program.uniformBlockBytes, 112);

    QByteArray block(program->program.uniformBlockBytes, '\0');
    const WeUniform* color = findUniform(*program, QStringLiteral("g_Color"));
    const WeUniform* basis = findUniform(*program, QStringLiteral("g_Basis"));
    const WeUniform* array = findUniform(*program, QStringLiteral("g_Array"));
    const WeUniform* count = findUniform(*program, QStringLiteral("g_Count"));
    QVERIFY(color != nullptr);
    QVERIFY(basis != nullptr);
    QVERIFY(array != nullptr);
    QVERIFY(count != nullptr);
    QCOMPARE(color->offset, 0);
    QCOMPARE(basis->offset, 16);
    QCOMPARE(basis->size, 48);
    QCOMPARE(array->offset, 64);
    QCOMPARE(array->size, 32);
    QCOMPARE(count->offset, 96);
    QCOMPARE(count->defaults, QList<qreal>{2});

    // 逐个分量写入
    const QList<qreal> colorValues{0.25, 0.5, 0.75, 1.0};
    QVERIFY(writeWeUniformByName(*program, QStringLiteral("g_Color"), colorValues, &block));
    for (qint32 component = 0; component < colorValues.size(); ++component)
    {
        QCOMPARE(readFloat(block, color->offset + component * 4),
                 colorValues.at(static_cast<qsizetype>(component)));
    }
    // 只给一个分量时广播到整个向量
    QVERIFY(writeWeUniformByName(*program, QStringLiteral("g_Color"), {0.5}, &block));
    for (qint32 component = 0; component < 4; ++component)
    {
        QCOMPARE(readFloat(block, color->offset + component * 4), 0.5);
    }
    // mat3 按列主序，每列补齐到 16 字节
    QVERIFY(writeWeUniformByName(*program, QStringLiteral("g_Basis"),
                                 {1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0}, &block));
    for (qint32 index = 0; index < 9; ++index)
    {
        const qint32 offset = basis->offset + (index / 3) * 16 + (index % 3) * 4;
        QCOMPARE(readFloat(block, offset), static_cast<qreal>(index + 1));
    }
    QCOMPARE(readFloat(block, basis->offset + 12), 0.0);
    // 数组元素按 16 字节步长排列
    QVERIFY(writeWeUniformByName(*program, QStringLiteral("g_Array"), {1.5, 2.5}, &block));
    QCOMPARE(readFloat(block, array->offset), 1.5);
    QCOMPARE(readFloat(block, array->offset + 16), 2.5);
    // 整数 uniform 四舍五入
    QVERIFY(writeWeUniformByName(*program, QStringLiteral("g_Count"), {2.6}, &block));
    QCOMPARE(readInt(block, count->offset), 3);

    // 没有该名字时返回 false，块不变
    const QByteArray before = block;
    QVERIFY(!writeWeUniformByName(*program, QStringLiteral("g_Missing"), {1.0}, &block));
    QCOMPARE(block, before);
    // 越出块的写入被忽略
    WeUniform outside;
    outside.name = QStringLiteral("g_Outside");
    outside.type = WeValueType::Float;
    outside.offset = block.size() - 2;
    outside.size = 4;
    writeWeUniform(outside, {1.0}, &block);
    QCOMPARE(block, before);
    // 空分量与空块都是空操作
    writeWeUniform(*color, {}, &block);
    writeWeUniform(*color, {1.0}, nullptr);
    QCOMPARE(block, before);
}

void WeShaderTranslatorTest::writeUniform_matrixArray()
{
    const QByteArray fragment = QByteArrayLiteral(
        "uniform mat3 g_Basis[2];\n"
        "void main()\n"
        "{\n"
        "    gl_FragColor = vec4(g_Basis[0][0]);\n"
        "}\n");
    QString error;
    const std::optional<WeProgram> program =
        translateWeShader(QStringLiteral("matrixArray"), minimalVertex(), fragment, {}, &error);
    QVERIFY2(program.has_value(), qPrintable(error));
    const WeUniform* basis = findUniform(*program, QStringLiteral("g_Basis"));
    QVERIFY(basis != nullptr);
    QCOMPARE(basis->type, WeValueType::Mat3);
    QCOMPARE(basis->arrayLength, 2);
    // 元素步长 48（mat3 的 3 列各补齐到 16 字节）
    QCOMPARE(basis->size, 96);
    QCOMPARE(program->program.uniformBlockBytes, 96);

    QByteArray block(program->program.uniformBlockBytes, '\0');
    QList<qreal> values;
    for (qint32 index = 1; index <= 18; ++index)
    {
        values.append(static_cast<qreal>(index));
    }
    writeWeUniform(*basis, values, &block);
    for (qint32 element = 0; element < 2; ++element)
    {
        for (qint32 component = 0; component < 9; ++component)
        {
            const qint32 offset =
                basis->offset + element * 48 + (component / 3) * 16 + (component % 3) * 4;
            QCOMPARE(readFloat(block, offset), static_cast<qreal>(element * 9 + component + 1));
        }
        // 每列末尾的 4 字节补齐保持 0
        for (qint32 column = 0; column < 3; ++column)
        {
            QCOMPARE(readFloat(block, basis->offset + element * 48 + column * 16 + 12), 0.0);
        }
    }
}

void WeShaderTranslatorTest::translate_promotesVectorWidth()
{
    // WE 内置素材里同一个 uniform 在顶点是 vec2、片元是 vec4（如 clouds 的 g_CloudSpeeds）
    const QByteArray vertex =
        QByteArrayLiteral("uniform vec2 g_Clouds; // {\"material\": \"clouds\"}\n") +
        minimalVertex();
    const QByteArray fragment =
        QByteArrayLiteral(
            "uniform vec4 g_Clouds; // {\"material\": \"clouds\", \"default\": "
            "\"1 2 3 4\"}\n") +
        minimalFragment();
    QString error;
    const std::optional<WeProgram> program =
        translateWeShader(QStringLiteral("promote"), vertex, fragment, {}, &error);
    QVERIFY2(program.has_value(), qPrintable(error));
    QCOMPARE(program->uniforms.size(), 1);
    QCOMPARE(program->uniforms.at(0).type, WeValueType::Vec4);
    QCOMPARE(program->uniforms.at(0).size, 16);
    QCOMPARE(program->uniforms.at(0).materialKey, QStringLiteral("clouds"));
    // 注解按字段合并：顶点给了材质键，片元给了默认值
    QCOMPARE(program->uniforms.at(0).defaults, (QList<qreal>{1.0, 2.0, 3.0, 4.0}));
    QVERIFY(program->program.vertexGlsl.contains("vec4 g_Clouds;"));
    QVERIFY(program->program.fragmentGlsl.contains("vec4 g_Clouds;"));
}

void WeShaderTranslatorTest::parseShaderValue_variants()
{
    QCOMPARE(parseShaderValue(QJsonValue(1.5)), QList<qreal>{1.5});
    QCOMPARE(parseShaderValue(QJsonValue(true)), QList<qreal>{1.0});
    QCOMPARE(parseShaderValue(QJsonValue(false)), QList<qreal>{0.0});
    QCOMPARE(parseShaderValue(QJsonValue(QStringLiteral("1 1 1"))), (QList<qreal>{1.0, 1.0, 1.0}));
    QCOMPARE(parseShaderValue(QJsonValue(QStringLiteral("0.0, 1.0"))), (QList<qreal>{0.0, 1.0}));
    QCOMPARE(parseShaderValue(QJsonValue(QJsonArray{1.0, 2.0, 3.0})),
             (QList<qreal>{1.0, 2.0, 3.0}));
    QCOMPARE(parseShaderValue(QJsonValue(QJsonObject{{QStringLiteral("value"), 2.5}})),
             QList<qreal>{2.5});
    QCOMPARE(parseShaderValue(QJsonValue(
                 QJsonObject{{QStringLiteral("value"),
                              QJsonObject{{QStringLiteral("value"), QStringLiteral("3 4")}}}})),
             (QList<qreal>{3.0, 4.0}));

    // 无法解析或分量过多返回空
    QVERIFY(parseShaderValue(QJsonValue(QStringLiteral("abc"))).isEmpty());
    QVERIFY(parseShaderValue(QJsonValue(QJsonObject{{QStringLiteral("other"), 1.0}})).isEmpty());
    QVERIFY(parseShaderValue(QJsonValue()).isEmpty());
    QVERIFY(parseShaderValue(QJsonValue(QStringLiteral("1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 "
                                                       "16 17")))
                .isEmpty());
    QVERIFY(parseShaderValue(QJsonValue(QJsonArray{1.0, QStringLiteral("x")})).isEmpty());
}

QTEST_GUILESS_MAIN(WeShaderTranslatorTest)

#include "tst_we_shadertranslator.moc"
