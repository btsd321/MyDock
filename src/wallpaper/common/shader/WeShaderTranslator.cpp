/**
 * @file   WeShaderTranslator.cpp
 * @brief  WeShaderTranslator 实现：声明扫描与改写、std140 布局、兼容宏与顶点入口包装。
 *
 * @details
 * - 声明只认单行单个声明（`uniform T name[N]; // {注解}`），以限定词开头却不符合该形式的行
 *   直接判失败，避免把无法改写的声明交给编译器；
 * - 兼容宏按 WE 的 GLSL 语义定义：`mul(a, b)` 是行向量乘矩阵，即 `b * a`；
 * - 顶点阶段的原 `main` 经宏改名，包装入口按 `gl_VertexIndex` 生成覆盖整个目标的四边形：
 *   `a_Position` 是裁剪空间坐标（x、y ∈ [-1, 1]，y 向下与 rhi 约定一致），`a_TexCoord`
 *   的 (0, 0) 对应目标第 0 行第 0 列，因此 pass 之间纹理方向保持一致；
 * - 与 GLSL 450 关键字 / 保留字同名的标识符先改名为 `mydock_<原名>`（`sample`、`filter` 等
 *   在旧式 GLSL 里是合法变量名，到 450 里就成了关键字）。
 */
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <cstring>

#include "wallpaper/common/shader/ShaderPreprocessor.hpp"
#include "wallpaper/common/shader/ShaderSource.hpp"
#include "wallpaper/common/shader/WeShaderLayout.hpp"
#include "wallpaper/common/shader/WeShaderLexer.hpp"
#include "wallpaper/common/shader/WeShaderTranslator.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
using detail::Declaration;
using detail::MergedUniform;
using detail::StageScan;
/// 用户属性对象（`{"value": ...}`）的最大解包层数。
constexpr qint32 kMaxValueUnwrapDepth = 4;

/// 一个值最多展开的分量数（mat4）。
constexpr qsizetype kMaxValueComponents = 16;

/// 包装后的顶点入口：先填顶点输入，再调用改名后的原入口。
constexpr const char* kVertexEntry = R"glsl(
#undef main
void main()
{
    const vec2 mydock_corners[6] = vec2[6](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
                                           vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0));
    vec2 mydock_corner = mydock_corners[gl_VertexIndex];
    vec2 mydock_clip = mydock_corner * 2.0 - 1.0;
)glsl";

/**
 * @brief 解包用户属性对象。
 * @param value 原值。
 * @return 最内层的 `value`；不是用户属性对象时原样返回。
 */
QJsonValue unwrapValue(const QJsonValue& value)
{
    QJsonValue current = value;
    for (qint32 depth = 0; depth < kMaxValueUnwrapDepth && current.isObject(); ++depth)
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

/**
 * @brief 把分量写成 float 或 int。
 * @param integer 是否按 32 位整数写。
 * @param value 分量。
 * @param at 写入位置（4 字节）。
 */
void writeComponent(bool integer, qreal value, char* at)
{
    if (integer)
    {
        const qint32 number =
            static_cast<qint32>(qBound(-2147483647.0, std::round(value), 2147483647.0));
        std::memcpy(at, &number, sizeof(number));
    }
    else
    {
        // std140 的 float 是 32 位单精度
        const float number = static_cast<float>(value);
        std::memcpy(at, &number, sizeof(number));
    }
}
}  // namespace

WeShaderAnnotations scanShaderAnnotations(const QByteArray& vertex, const QByteArray& fragment)
{
    WeShaderAnnotations annotations;
    for (const QByteArray* source : {&vertex, &fragment})
    {
        const QList<QByteArray> lines = source->split('\n');
        bool inBlockComment = false;
        for (const QByteArray& rawLine : lines)
        {
            // 块注释里的 `[COMBO]` 与采样器声明不是生效代码，先遮掉再匹配
            const QByteArray line = detail::maskBlockComments(rawLine, &inBlockComment).trimmed();
            if (line.startsWith("//"))
            {
                const QByteArray comment = line.mid(2).trimmed();
                if (!comment.startsWith("[COMBO]"))
                {
                    continue;
                }
                const QJsonObject object = detail::parseAnnotation(comment.mid(7));
                const QString combo = object.value(QStringLiteral("combo")).toString();
                const QList<qreal> value =
                    parseShaderValue(object.value(QStringLiteral("default")));
                if (!combo.isEmpty() && !annotations.comboDefaults.contains(combo))
                {
                    annotations.comboDefaults.insert(
                        combo, value.isEmpty()
                                   ? 0
                                   : static_cast<qint32>(qBound(
                                         -2147483647.0, std::round(value.at(0)), 2147483647.0)));
                }
                continue;
            }
            Declaration declaration;
            bool malformed = false;
            if (!detail::parseDeclaration(line, &declaration, &malformed) ||
                declaration.qualifier != "uniform" || !declaration.type.startsWith("sampler"))
            {
                continue;
            }
            const qint32 slot = detail::samplerSlot(declaration.name);
            if (slot < 0 || annotations.samplers.contains(slot))
            {
                continue;
            }
            WeSamplerInfo info;
            info.defaultTexture =
                declaration.annotation.value(QStringLiteral("default")).toString();
            info.combo = declaration.annotation.value(QStringLiteral("combo")).toString();
            annotations.samplers.insert(slot, info);
        }
    }
    return annotations;
}

std::optional<WeProgram> translateWeShader(const QString& name, const QByteArray& vertex,
                                           const QByteArray& fragment,
                                           const QHash<QString, qint32>& combos, QString* error)
{
    if (vertex.size() > kMaxShaderSourceBytes || fragment.size() > kMaxShaderSourceBytes)
    {
        detail::setError(error,
                         QStringLiteral("着色器源码超过 %1 字节").arg(kMaxShaderSourceBytes));
        return std::nullopt;
    }
    QByteArray defines;
    if (!detail::comboDefines(combos, &defines, error))
    {
        return std::nullopt;
    }
    QString stageError;
    const std::optional<QByteArray> vertexActive =
        preprocessConditionals(vertex, combos, &stageError);
    if (!vertexActive.has_value())
    {
        detail::setError(error, QStringLiteral("%1.vert 条件编译失败：%2").arg(name, stageError));
        return std::nullopt;
    }
    const std::optional<QByteArray> fragmentActive =
        preprocessConditionals(fragment, combos, &stageError);
    if (!fragmentActive.has_value())
    {
        detail::setError(error, QStringLiteral("%1.frag 条件编译失败：%2").arg(name, stageError));
        return std::nullopt;
    }

    StageScan vertexScan;
    StageScan fragmentScan;
    // WE 的旧式 GLSL 允许把 `sample`、`filter` 这类后来成为关键字的词当标识符；
    // 生成 GLSL 450 之前统一改名，否则 glslang 会把它们当关键字拒收
    const QByteArray vertexRenamed = detail::renameReservedIdentifiers(*vertexActive);
    const QByteArray fragmentRenamed = detail::renameReservedIdentifiers(*fragmentActive);
    if (!detail::scanStage(vertexRenamed, name + QStringLiteral(".vert"), &vertexScan, error) ||
        !detail::scanStage(fragmentRenamed, name + QStringLiteral(".frag"), &fragmentScan, error))
    {
        return std::nullopt;
    }

    WeProgram result;
    QList<MergedUniform> merged;
    qint32 blockBytes = 0;
    if (!detail::layoutUniforms(vertexScan, fragmentScan, &merged, &result.uniforms, &blockBytes,
                                error))
    {
        return std::nullopt;
    }
    QList<Declaration> varyings;
    if (!detail::assignVaryings(vertexScan, fragmentScan, &varyings, error))
    {
        return std::nullopt;
    }
    qint32 maxSlot = -1;
    QByteArray vertexSamplers;
    QByteArray fragmentSamplers;
    if (!detail::samplerDeclarations(vertexScan, &maxSlot, &vertexSamplers, error) ||
        !detail::samplerDeclarations(fragmentScan, &maxSlot, &fragmentSamplers, error))
    {
        return std::nullopt;
    }

    // 两个阶段共用 uniform 块与 combo 定义，但 `#extension` 只属于声明它的那个阶段
    const QByteArray stageDefines = detail::uniformBlock(merged);
    const QByteArray vertexHeader =
        detail::stageHeader(vertexScan.extensions, defines, stageDefines);
    const QByteArray fragmentHeader =
        detail::stageHeader(fragmentScan.extensions, defines, stageDefines);

    // 顶点阶段：声明两阶段 varying 的并集，片元阶段读到的每个量都有对应输出
    QByteArray vertexOut = vertexHeader + vertexSamplers;
    for (qsizetype location = 0; location < varyings.size(); ++location)
    {
        vertexOut += "layout(location = " + QByteArray::number(location) + ") out " +
                     varyings.at(location).type + ' ' + varyings.at(location).name + ";\n";
    }
    QByteArray assignments;
    for (const Declaration& attribute : std::as_const(vertexScan.attributes))
    {
        const QByteArray assignment = detail::attributeAssignment(attribute);
        if (assignment.isEmpty() || attribute.arrayLength != 0)
        {
            detail::setError(error, QStringLiteral("不支持的顶点输入：%1 %2")
                                        .arg(QString::fromUtf8(attribute.type),
                                             QString::fromUtf8(attribute.name)));
            return std::nullopt;
        }
        vertexOut += attribute.type + ' ' + attribute.name + ";\n";
        assignments += assignment;
    }
    vertexOut += "#define main mydock_we_main\n";
    const QByteArray vertexBody = vertexScan.body.join('\n');
    vertexOut += vertexBody;
    vertexOut += '\n';
    vertexOut += kVertexEntry;
    vertexOut += assignments;
    vertexOut += "    mydock_we_main();\n}\n";

    QByteArray fragmentOut = fragmentHeader + fragmentSamplers;
    for (qsizetype location = 0; location < varyings.size(); ++location)
    {
        const Declaration& varying = varyings.at(location);
        const bool used = std::any_of(fragmentScan.varyings.cbegin(), fragmentScan.varyings.cend(),
                                      [&varying](const Declaration& own)
                                      {
                                          return own.name == varying.name;
                                      });
        if (used)
        {
            fragmentOut += "layout(location = " + QByteArray::number(location) + ") in " +
                           varying.type + ' ' + varying.name + ";\n";
        }
    }
    // `gl_` 前缀的宏名是保留名，不能用 #define 改名，因此直接替换标识符
    fragmentOut += "layout(location = 0) out vec4 mydock_FragColor;\n";
    const QByteArray fragmentBody =
        detail::replaceIdentifier(fragmentScan.body.join('\n'), "gl_FragColor", "mydock_FragColor");
    fragmentOut += fragmentBody;
    fragmentOut += '\n';

    if (vertexOut.size() > kMaxShaderSourceBytes || fragmentOut.size() > kMaxShaderSourceBytes)
    {
        detail::setError(error,
                         QStringLiteral("着色器改写后超过 %1 字节").arg(kMaxShaderSourceBytes));
        return std::nullopt;
    }

    result.program.cacheKey = programCacheKey(name, combos);
    result.program.vertexGlsl = vertexOut;
    result.program.fragmentGlsl = fragmentOut;
    result.program.uniformBlockBytes = blockBytes;
    result.program.textureSlotCount = maxSlot + 1;
    for (const WeUniform& uniform : std::as_const(result.uniforms))
    {
        result.program.uniforms.append({uniform.name, uniform.offset, uniform.size});
    }
    result.combos = combos;
    // 只看生效代码：注释里的 `g_Time` / `g_Frametime` 不算引用。`g_Frametime` 同样让帧随时间
    // 变化（累积、反馈类效果靠它推进），因此和 `g_Time` 一起作为「动画」判据。
    const QByteArray vertexCode = detail::maskComments(vertexBody);
    const QByteArray fragmentCode = detail::maskComments(fragmentBody);
    result.usesTime = detail::containsIdentifier(vertexCode, "g_Time") ||
                      detail::containsIdentifier(fragmentCode, "g_Time") ||
                      detail::containsIdentifier(vertexCode, "g_Frametime") ||
                      detail::containsIdentifier(fragmentCode, "g_Frametime");
    return result;
}

QList<qreal> parseShaderValue(const QJsonValue& value)
{
    const QJsonValue unwrapped = unwrapValue(value);
    QList<qreal> components;
    if (unwrapped.isDouble())
    {
        const qreal number = unwrapped.toDouble();
        if (std::isfinite(number))
        {
            components.append(number);
        }
        return components;
    }
    if (unwrapped.isBool())
    {
        components.append(unwrapped.toBool() ? 1.0 : 0.0);
        return components;
    }
    if (unwrapped.isString())
    {
        // 分量以空格或逗号分隔（`"1 1 1"`、`"0.0, 1.0"`）
        QString text = unwrapped.toString();
        text.replace(QLatin1Char(','), QLatin1Char(' '));
        const QStringList parts = text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (const QString& part : parts)
        {
            bool ok = false;
            const qreal number = part.toDouble(&ok);
            if (!ok || !std::isfinite(number) || components.size() >= kMaxValueComponents)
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
            if (!element.isDouble() || !std::isfinite(element.toDouble()) ||
                components.size() >= kMaxValueComponents)
            {
                return {};
            }
            components.append(element.toDouble());
        }
    }
    return components;
}

void writeWeUniform(const WeUniform& uniform, const QList<qreal>& values, QByteArray* block)
{
    if (values.isEmpty() || block == nullptr || uniform.offset < 0 ||
        qint64{uniform.offset} + uniform.size > block->size())
    {
        return;
    }
    char* base = block->data() + uniform.offset;
    const bool integer = uniform.type == WeValueType::Int;
    const qint32 components = detail::componentCount(uniform.type);
    if (uniform.arrayLength > 0)
    {
        // 数组：按元素依次填，元素步长按 std140，元素内分量按类型排（mat3 每列补齐到 16 字节）
        const qint32 stride = detail::arrayStride(uniform.type);
        const qsizetype count =
            qMin<qsizetype>(values.size(), qint64{uniform.arrayLength} * components);
        for (qsizetype index = 0; index < count; ++index)
        {
            const qsizetype element = index / components;
            const qsizetype component = index % components;
            writeComponent(
                integer, values.at(index),
                base + element * stride + detail::componentOffset(uniform.type, component));
        }
        return;
    }
    if (uniform.type == WeValueType::Mat3 || uniform.type == WeValueType::Mat4)
    {
        // 列主序；mat3 每列 vec3 补齐到 16 字节，mat4 的 16 个分量紧密排列
        for (qsizetype index = 0; index < qMin<qsizetype>(values.size(), components); ++index)
        {
            writeComponent(false, values.at(index),
                           base + detail::componentOffset(uniform.type, index));
        }
        return;
    }
    for (qint32 component = 0; component < components; ++component)
    {
        if (values.size() == 1)
        {
            writeComponent(integer, values.at(0), base + component * 4);
        }
        else if (component < values.size())
        {
            writeComponent(integer, values.at(component), base + component * 4);
        }
    }
}

bool writeWeUniformByName(const WeProgram& program, const QString& name, const QList<qreal>& values,
                          QByteArray* block)
{
    for (const WeUniform& uniform : program.uniforms)
    {
        if (uniform.name == name)
        {
            writeWeUniform(uniform, values, block);
            return true;
        }
    }
    return false;
}
}  // namespace my_dock::wallpaper::scene
