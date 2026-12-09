/**
 * @file   ShaderSource.cpp
 * @brief  ShaderSource 实现：std140 布局、#include 展开、combo 宏注入与内置图层着色器。
 *
 * @note 内置着色器源码以 GLSL 450 原文写在本文件，顶点与片元共用同一个 uniform 块声明。
 */
#include <QSet>
#include <QStringList>
#include <algorithm>

#include "wallpaper/common/shader/ShaderSource.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
/**
 * @brief uniform 类型在 std140 下的大小与对齐。
 */
struct TypeLayout
{
    qint32 size{0};   ///< 字节数
    qint32 align{0};  ///< 对齐字节数
};

/**
 * @brief 取 uniform 类型的 std140 大小与对齐。
 * @param type 类型。
 * @return 大小与对齐；vec3 占 12 字节但按 16 对齐。
 */
TypeLayout typeLayout(UniformType type)
{
    switch (type)
    {
        case UniformType::Float:
        case UniformType::Int:
            return {4, 4};
        case UniformType::Vec2:
            return {8, 8};
        case UniformType::Vec3:
            return {12, 16};
        case UniformType::Vec4:
            return {16, 16};
        case UniformType::Mat4:
            return {64, 16};
    }
    return {0, 0};
}

/**
 * @brief 把值向上对齐到 align 的整数倍。
 * @param value 值。
 * @param align 对齐字节数（正数）。
 * @return 对齐后的值。
 */
qint32 alignUp(qint32 value, qint32 align)
{
    return ((value + align - 1) / align) * align;
}

/**
 * @brief 把一行里的注释（`//` 与 `/* … *\/`）遮成空格，字节位置与行数不变。
 * @param line 一行源码。
 * @param inBlock 跨行块注释状态：进入时为 true 表示本行开头在块注释里，返回时更新。
 * @return 遮掉注释后的行；被遮掉的字符都换成了空格。
 * @note `#include` 的识别只看这份副本：注释里的 `#include` 不会被展开，`#include "x" //
 *       说明` 这种行尾注释也不影响指令。块注释里被注释掉的代码行保持原样输出。
 */
QByteArray maskLineComments(const QByteArray& line, bool* inBlock)
{
    QByteArray masked = line;
    for (qsizetype index = 0; index < masked.size(); ++index)
    {
        const char current = line.at(index);
        if (*inBlock)
        {
            const char next = index + 1 < line.size() ? line.at(index + 1) : '\0';
            masked[index] = ' ';
            if (current == '*' && next == '/')
            {
                masked[index + 1] = ' ';
                ++index;
                *inBlock = false;
            }
            continue;
        }
        if (current != '/')
        {
            continue;
        }
        const char next = index + 1 < line.size() ? line.at(index + 1) : '\0';
        if (next == '/')
        {
            for (qsizetype at = index; at < masked.size(); ++at)
            {
                masked[at] = ' ';
            }
            return masked;
        }
        if (next == '*')
        {
            *inBlock = true;
            masked[index] = ' ';
            masked[index + 1] = ' ';
            ++index;
        }
    }
    return masked;
}

/**
 * @brief 从一行 `#include` 指令里取出文件名。
 * @param line 已去除首尾空白的行（注释已遮成空格）。
 * @return 文件名；不是 include 指令或引号不成对返回空串。
 */
QString includeName(const QByteArray& line)
{
    if (!line.startsWith("#include"))
    {
        return {};
    }
    const QByteArray rest = line.mid(8).trimmed();
    if (rest.size() < 3)
    {
        return {};
    }
    const char open = rest.at(0);
    const char close = open == '<' ? '>' : '"';
    if ((open != '<' && open != '"') || rest.at(rest.size() - 1) != close)
    {
        return {};
    }
    return QString::fromUtf8(rest.mid(1, rest.size() - 2));
}

/**
 * @brief 递归展开 include。
 * @param source 当前层源码。
 * @param resolver 取文件回调。
 * @param depth 当前嵌套深度。
 * @param out 累积输出。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 * @note 注释先遮成空格再识别指令：被注释掉的 `#include` 不会被展开，行尾注释也不影响识别。
 *       `#if 0` 之类的条件分支不在这里求值（条件编译在 `preprocessConditionals()` 里做，
 *       那时 include 已经展开完毕），因此不生效分支里的 `#include` 仍会被展开。
 */
bool expandInto(const QByteArray& source, const IncludeResolver& resolver, qint32 depth,
                QByteArray* out, QString* error)
{
    if (depth > kMaxIncludeDepth)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("着色器 #include 嵌套超过 %1 层").arg(kMaxIncludeDepth);
        }
        return false;
    }
    const QList<QByteArray> lines = source.split('\n');
    bool inBlockComment = false;
    for (const QByteArray& rawLine : lines)
    {
        const QString name = includeName(maskLineComments(rawLine, &inBlockComment).trimmed());
        if (name.isEmpty())
        {
            out->append(rawLine);
            out->append('\n');
        }
        else
        {
            const std::optional<QByteArray> included = resolver ? resolver(name) : std::nullopt;
            if (!included.has_value())
            {
                if (error != nullptr)
                {
                    *error = QStringLiteral("着色器 #include 找不到：%1").arg(name);
                }
                return false;
            }
            if (!expandInto(*included, resolver, depth + 1, out, error))
            {
                return false;
            }
        }
        if (out->size() > kMaxShaderSourceBytes)
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("着色器展开后超过 %1 字节").arg(kMaxShaderSourceBytes);
            }
            return false;
        }
    }
    return true;
}

/// 内置图层 / 网格着色器共用的 uniform 块声明（顶点与片元共用）。
constexpr const char* kLayerBlock = R"glsl(
layout(std140, binding = 0) uniform LayerParams
{
    mat4 g_ModelViewProjectionMatrix;
    vec4 g_Color;
    vec4 g_UvRect;
};
)glsl";

/// 内置图层顶点着色器：按顶点编号生成单位四边形（中心在原点，边长 1）。
constexpr const char* kLayerVertexBody = R"glsl(
layout(location = 0) out vec2 v_TexCoord;

void main()
{
    const vec2 corners[6] = vec2[6](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
                                    vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0));
    vec2 corner = corners[gl_VertexIndex];
    v_TexCoord = g_UvRect.xy + corner * g_UvRect.zw;
    gl_Position = g_ModelViewProjectionMatrix * vec4(corner.x - 0.5, 0.5 - corner.y, 0.0, 1.0);
}
)glsl";

/// 内置图层片元着色器：纹理 × 颜色乘子 × alpha。
constexpr const char* kLayerFragmentBody = R"glsl(
layout(binding = 1) uniform sampler2D g_Texture0;
layout(location = 0) in vec2 v_TexCoord;
layout(location = 0) out vec4 outColor;

void main()
{
    vec4 texel = texture(g_Texture0, v_TexCoord);
    float alpha = texel.a * g_Color.a;
    vec3 rgb = texel.rgb * g_Color.rgb;
#ifdef MYDOCK_PREMULTIPLIED_OUTPUT
    outColor = vec4(rgb * alpha, alpha);
#else
    outColor = vec4(rgb, alpha);
#endif
}
)glsl";

/// 网格（puppet）顶点着色器：位置与贴图坐标来自顶点缓冲；骨骼下标与权重只作为顶点输入声明，
/// 当前不参与顶点变换。
constexpr const char* kMeshVertexBody = R"glsl(
layout(location = 0) in vec2 a_Position;
layout(location = 1) in vec2 a_TexCoord;
layout(location = 2) in uvec4 a_Bones;
layout(location = 3) in vec4 a_Weights;
layout(location = 0) out vec2 v_TexCoord;

void main()
{
    v_TexCoord = g_UvRect.xy + a_TexCoord * g_UvRect.zw;
    gl_Position = g_ModelViewProjectionMatrix * vec4(a_Position, 0.0, 1.0);
}
)glsl";

/**
 * @brief 判断 combo 名是否是合法标识符（与 `comboDefines()` 的要求一致）。
 * @param name combo 名。
 * @return 非空、首字符为字母或下划线、其余字符为字母 / 数字 / 下划线时返回 true。
 */
bool isComboIdentifier(const QString& name)
{
    const auto isIdentChar = [](QChar ch) -> bool
    {
        return (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) ||
               (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) ||
               (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) || ch == QLatin1Char('_');
    };
    if (name.isEmpty())
    {
        return false;
    }
    const QChar first = name.at(0);
    if (first >= QLatin1Char('0') && first <= QLatin1Char('9'))
    {
        return false;
    }
    return std::all_of(name.cbegin(), name.cend(), isIdentChar);
}
}  // namespace

std::optional<Std140Layout> layoutStd140(const QList<UniformDecl>& decls, QString* error)
{
    Std140Layout layout;
    QSet<QString> seen;
    qint32 offset = 0;
    for (const UniformDecl& decl : decls)
    {
        if (decl.name.isEmpty() || seen.contains(decl.name))
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("uniform 成员名为空或重复：%1").arg(decl.name);
            }
            return std::nullopt;
        }
        seen.insert(decl.name);
        const TypeLayout type = typeLayout(decl.type);
        offset = alignUp(offset, type.align);
        rhi::UniformMember member;
        member.name = decl.name;
        member.offset = offset;
        member.size = type.size;
        layout.members.append(member);
        offset += type.size;
        if (offset > rhi::kMaxUniformBytes)
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("uniform 块超过 %1 字节").arg(rhi::kMaxUniformBytes);
            }
            return std::nullopt;
        }
    }
    layout.totalBytes = alignUp(offset, 16);
    return layout;
}

std::optional<QByteArray> expandIncludes(const QByteArray& source, const IncludeResolver& resolver,
                                         QString* error)
{
    QByteArray out;
    out.reserve(source.size());
    if (!expandInto(source, resolver, 0, &out, error))
    {
        return std::nullopt;
    }
    return out;
}

/**
 * @brief 生成着色器程序的缓存键。
 */
QString programCacheKey(const QString& name, const QHash<QString, qint32>& combos)
{
    QStringList names = combos.keys();
    std::sort(names.begin(), names.end());
    QString key = name;
    for (const QString& combo : std::as_const(names))
    {
        const qint32 value = combos.value(combo);
        if (isComboIdentifier(combo))
        {
            key += QStringLiteral("|%1=%2").arg(combo).arg(value);
        }
        else
        {
            // combo 名来自不可信的材质 / 场景 json：名字里带 `|`、`=` 时按「长度:原文」编码，
            // 否则 `{A=1|B: 2}` 与 `{A:1, B:2}` 会拼出同一个键，命中别人的编译结果。
            // 合法标识符不会以数字开头，因此编码项与普通项永远不会互相混淆。
            key += QStringLiteral("|%1:%2=%3")
                       .arg(static_cast<qlonglong>(combo.size()))
                       .arg(combo)
                       .arg(value);
        }
    }
    return key;
}

rhi::ShaderProgram layerProgram(bool premultipliedOutput)
{
    const QByteArray header = QByteArrayLiteral("#version 450\n");
    const QByteArray block = QByteArray(kLayerBlock);
    rhi::ShaderProgram program;
    program.cacheKey = premultipliedOutput ? QStringLiteral("builtin/layer|premultiplied")
                                           : QStringLiteral("builtin/layer");
    program.vertexGlsl = header + block + QByteArray(kLayerVertexBody);
    QByteArray fragment = header;
    if (premultipliedOutput)
    {
        fragment += QByteArrayLiteral("#define MYDOCK_PREMULTIPLIED_OUTPUT 1\n");
    }
    program.fragmentGlsl = fragment + block + QByteArray(kLayerFragmentBody);

    const QList<UniformDecl> decls{
        {QStringLiteral("g_ModelViewProjectionMatrix"), UniformType::Mat4},
        {QStringLiteral("g_Color"), UniformType::Vec4},
        {QStringLiteral("g_UvRect"), UniformType::Vec4}};
    const std::optional<Std140Layout> layout = layoutStd140(decls, nullptr);
    if (layout.has_value())
    {
        program.uniforms = layout->members;
        program.uniformBlockBytes = layout->totalBytes;
    }
    program.textureSlotCount = 1;
    return program;
}

rhi::ShaderProgram meshProgram(bool premultipliedOutput)
{
    const QByteArray header = QByteArrayLiteral("#version 450\n");
    const QByteArray block = QByteArray(kLayerBlock);
    rhi::ShaderProgram program = layerProgram(premultipliedOutput);
    program.cacheKey = premultipliedOutput ? QStringLiteral("builtin/mesh|premultiplied")
                                           : QStringLiteral("builtin/mesh");
    program.vertexGlsl = header + block + QByteArray(kMeshVertexBody);
    return program;
}
}  // namespace my_dock::wallpaper::scene
