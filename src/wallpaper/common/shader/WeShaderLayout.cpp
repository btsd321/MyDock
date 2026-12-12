/**
 * @file   WeShaderLayout.cpp
 * @brief  声明扫描与 std140 布局实现。
 */
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>

#include "wallpaper/common/shader/WeShaderLayout.hpp"
#include "wallpaper/common/shader/WeShaderLexer.hpp"

namespace my_dock::wallpaper::scene::detail
{
namespace
{
/// 两个阶段共用的兼容宏：把 WE 宿主提供的 HLSL 风格写法映射到 GLSL 450。
constexpr const char* kCompatMacros = R"glsl(
#define mul(x, y) ((y) * (x))
#define frac fract
#define saturate(x) clamp((x), 0.0, 1.0)
#define lerp mix
#define atan2 atan
#define ddx dFdx
#define ddy dFdy
#define fmod mod
#define log10(x) (log2(x) * 0.30102999566398120)
#define CAST2(x) (vec2(x))
#define CAST3(x) (vec3(x))
#define CAST4(x) (vec4(x))
#define CAST3X3(x) (mat3(x))
#define texSample2D texture
#define texSample2DLod textureLod
)glsl";
}  // namespace
bool parseDeclaration(const QByteArray& line, Declaration* declaration, bool* malformed)
{
    *malformed = false;
    const QByteArray trimmed = line.trimmed();
    qsizetype wordEnd = 0;
    while (wordEnd < trimmed.size() && detail::isIdentChar(trimmed.at(wordEnd)))
    {
        ++wordEnd;
    }
    const QByteArray qualifier = trimmed.left(wordEnd);
    if (qualifier != "uniform" && qualifier != "varying" && qualifier != "attribute")
    {
        return false;
    }
    // 只有限定词的一行（多行声明）无法按单行单声明改写，按无法改写处理
    if (wordEnd >= trimmed.size())
    {
        *malformed = true;
        return false;
    }
    if (trimmed.at(wordEnd) != ' ' && trimmed.at(wordEnd) != '\t')
    {
        return false;
    }
    // 行尾注释既可能是 `//`，也可能是 `/* … */`；声明本身只取注释之前的部分
    qsizetype commentAt = trimmed.indexOf("//");
    const qsizetype blockAt = trimmed.indexOf("/*");
    if (blockAt >= 0 && (commentAt < 0 || blockAt < commentAt))
    {
        commentAt = blockAt;
    }
    const QByteArray code = (commentAt < 0 ? trimmed : trimmed.left(commentAt)).trimmed();
    static const QRegularExpression kPattern(QStringLiteral(
        R"(^(uniform|varying|attribute)\s+(?:(?:lowp|mediump|highp)\s+)?([A-Za-z_]\w*)\s+)"
        R"(([A-Za-z_]\w*)\s*(?:\[\s*(\d{1,6})\s*\])?\s*;$)"));
    const QRegularExpressionMatch match = kPattern.match(QString::fromUtf8(code));
    if (!match.hasMatch())
    {
        *malformed = true;
        return false;
    }
    // `[0]` 之类没有实际长度的数组：按标量写进块会让 `g_X[...]` 的引用编不过，直接判失败
    if (!match.captured(4).isEmpty() && match.captured(4).toInt() <= 0)
    {
        *malformed = true;
        return false;
    }
    declaration->qualifier = qualifier;
    declaration->type = match.captured(2).toUtf8();
    declaration->name = match.captured(3).toUtf8();
    declaration->arrayLength = match.captured(4).isEmpty() ? 0 : match.captured(4).toInt();
    if (commentAt < 0)
    {
        declaration->annotation = QJsonObject();
    }
    else if (trimmed.mid(commentAt, 2) == QByteArrayLiteral("//"))
    {
        declaration->annotation = detail::parseAnnotation(trimmed.mid(commentAt + 2));
    }
    else
    {
        // 块注释注解：去掉结尾的 `*/` 后按 JSON 解析
        QByteArray block = trimmed.mid(commentAt + 2);
        const qsizetype closeAt = block.lastIndexOf("*/");
        if (closeAt >= 0)
        {
            block.truncate(closeAt);
        }
        declaration->annotation = detail::parseAnnotation(block);
    }
    return true;
}
/**
 * @brief 扫描一个已求值条件编译的阶段源码。
 * @param source 源码。
 * @param stage 阶段名（错误信息用）。
 * @param out 扫描结果。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；出现无法改写的声明时返回 false。
 * @note 声明识别前先把块注释遮成空格（见 `detail::maskBlockComments()`），跨行块注释里的声明不会被
 *       当成生效代码；`#extension` 行单独收集，由调用方提到 `#version` 之后。
 */
bool scanStage(const QByteArray& source, const QString& stage, StageScan* out, QString* error)
{
    const QList<QByteArray> lines = source.split('\n');
    QSet<QByteArray> seenExtensions;
    bool inBlockComment = false;
    for (qsizetype index = 0; index < lines.size(); ++index)
    {
        const QByteArray code = detail::maskBlockComments(lines.at(index), &inBlockComment);
        const QByteArray trimmed = code.trimmed();
        if (trimmed.startsWith("#extension"))
        {
            // `#extension` 必须在所有非预处理记号之前：先摘出来，由 translateWeShader()
            // 统一放到生成的 `#version 450` 之后
            if (!seenExtensions.contains(trimmed))
            {
                seenExtensions.insert(trimmed);
                out->extensions.append(trimmed);
            }
            // 保留指令之前的原文前缀：`*/ #extension ...` 这类行若整行丢弃，
            // 前面块的 `/*` 就失去闭合，后面的 body 会被当成注释吞掉
            const qsizetype directiveAt = code.indexOf(trimmed);
            out->body.append(directiveAt > 0 ? lines.at(index).left(directiveAt) : QByteArray());
            continue;
        }
        Declaration declaration;
        bool malformed = false;
        if (!parseDeclaration(code, &declaration, &malformed))
        {
            if (malformed)
            {
                setError(error, QStringLiteral("%1 第 %2 行的声明无法改写：%3")
                                    .arg(stage)
                                    .arg(index + 1)
                                    .arg(QString::fromUtf8(lines.at(index).trimmed())));
                return false;
            }
            out->body.append(lines.at(index));
            continue;
        }
        // 声明行只保留声明之前的原文前缀：`/* 说明 */ uniform ...`、`*/ uniform ...` 这类行
        // 里注释的开头 / 结尾与声明同行，整行丢弃会让注释失去闭合，保留前缀则注释仍然有效。
        // 声明本身由生成的 uniform 块替代，行号仍与原文对齐（前缀后内容为空）。
        // 在原文里把声明本身遮成空格（而不是丢掉整行）：行内前后可能还有注释开头 / 结尾，
        // 遮空既让注释配对保持完整，也让行号与列宽不变
        const qsizetype declarationAt = code.indexOf(trimmed);
        QByteArray bodyLine = lines.at(index);
        if (declarationAt >= 0 && declarationAt < bodyLine.size())
        {
            const qsizetype blankCount =
                qMin<qsizetype>(trimmed.size(), bodyLine.size() - declarationAt);
            bodyLine.replace(declarationAt, blankCount, QByteArray(blankCount, ' '));
        }
        out->body.append(bodyLine);
        if (declaration.qualifier == "uniform")
        {
            if (declaration.type.startsWith("sampler"))
            {
                out->samplers.append(declaration);
            }
            else
            {
                out->uniforms.append(declaration);
            }
        }
        else if (declaration.qualifier == "varying")
        {
            out->varyings.append(declaration);
        }
        else
        {
            out->attributes.append(declaration);
        }
    }
    return true;
}
/**
 * @brief GLSL 类型名转 uniform 值类型。
 * @param type 类型原文。
 * @return 值类型；不支持的类型返回 nullopt。
 */
std::optional<WeValueType> valueTypeOf(const QByteArray& type)
{
    if (type == "float")
    {
        return WeValueType::Float;
    }
    if (type == "int" || type == "bool")
    {
        return WeValueType::Int;
    }
    if (type == "vec2")
    {
        return WeValueType::Vec2;
    }
    if (type == "vec3")
    {
        return WeValueType::Vec3;
    }
    if (type == "vec4")
    {
        return WeValueType::Vec4;
    }
    if (type == "mat3")
    {
        return WeValueType::Mat3;
    }
    if (type == "mat4")
    {
        return WeValueType::Mat4;
    }
    return std::nullopt;
}
/**
 * @brief 值类型的分量数。
 * @param type 值类型。
 * @return 分量数（mat3 为 9、mat4 为 16）。
 */
qint32 componentCount(WeValueType type)
{
    switch (type)
    {
        case WeValueType::Float:
        case WeValueType::Int:
            return 1;
        case WeValueType::Vec2:
            return 2;
        case WeValueType::Vec3:
            return 3;
        case WeValueType::Vec4:
            return 4;
        case WeValueType::Mat3:
            return 9;
        case WeValueType::Mat4:
            return 16;
    }
    return 1;
}
/**
 * @brief 值类型在 std140 下的大小（不含数组步长补齐）。
 * @param type 值类型。
 * @return 字节数；mat3 每列补齐到 16 字节。
 */
qint32 baseSize(WeValueType type)
{
    switch (type)
    {
        case WeValueType::Float:
        case WeValueType::Int:
            return 4;
        case WeValueType::Vec2:
            return 8;
        case WeValueType::Vec3:
            return 12;
        case WeValueType::Vec4:
            return 16;
        case WeValueType::Mat3:
            return 48;
        case WeValueType::Mat4:
            return 64;
    }
    return 4;
}
/**
 * @brief 值类型在 std140 下的对齐。
 * @param type 值类型。
 * @return 对齐字节数。
 */
qint32 baseAlign(WeValueType type)
{
    switch (type)
    {
        case WeValueType::Float:
        case WeValueType::Int:
            return 4;
        case WeValueType::Vec2:
            return 8;
        default:
            return 16;
    }
}
/**
 * @brief 把值向上对齐。
 * @param value 值。
 * @param align 对齐（正数）。
 * @return 对齐后的值。
 */
qint32 alignUp(qint32 value, qint32 align)
{
    return ((value + align - 1) / align) * align;
}
/**
 * @brief 数组元素在 std140 下的步长。
 * @param type 元素类型。
 * @return 步长（至少 16 字节）。
 */
qint32 arrayStride(WeValueType type)
{
    return alignUp(baseSize(type), 16);
}
/**
 * @brief 一个分量在 std140 元素内的字节偏移。
 * @param type 值类型。
 * @param component 分量下标。
 * @return 字节偏移；mat3 的每列补齐到 16 字节。
 */
qint32 componentOffset(WeValueType type, qsizetype component)
{
    if (type == WeValueType::Mat3)
    {
        return static_cast<qint32>((component / 3) * 16 + (component % 3) * 4);
    }
    return static_cast<qint32>(component * 4);
}
/**
 * @brief 值类型对应的 GLSL 类型名。
 * @param type 值类型。
 * @return 类型名。
 */
QByteArray valueTypeName(WeValueType type)
{
    switch (type)
    {
        case WeValueType::Float:
            return QByteArrayLiteral("float");
        case WeValueType::Int:
            return QByteArrayLiteral("int");
        case WeValueType::Vec2:
            return QByteArrayLiteral("vec2");
        case WeValueType::Vec3:
            return QByteArrayLiteral("vec3");
        case WeValueType::Vec4:
            return QByteArrayLiteral("vec4");
        case WeValueType::Mat3:
            return QByteArrayLiteral("mat3");
        case WeValueType::Mat4:
            return QByteArrayLiteral("mat4");
    }
    return QByteArrayLiteral("float");
}
/**
 * @brief 两个阶段声明同一个 uniform 时取兼容的类型。
 * @param first 前一阶段的值类型。
 * @param second 后一阶段的值类型。
 * @return 分量更多的浮点类型；整数、矩阵与跨类组合返回 nullopt。
 * @note WE 内置素材里同一个 uniform 可能顶点用 vec2、片元用 vec4（如 clouds 的
 *       `g_CloudSpeeds`），按更宽的类型声明进块时两边的引用仍然合法。
 */
std::optional<WeValueType> promoteValueType(WeValueType first, WeValueType second)
{
    const auto rank = [](WeValueType type) -> qint32
    {
        switch (type)
        {
            case WeValueType::Float:
                return 1;
            case WeValueType::Vec2:
                return 2;
            case WeValueType::Vec3:
                return 3;
            case WeValueType::Vec4:
                return 4;
            default:
                return 0;
        }
    };
    const qint32 firstRank = rank(first);
    const qint32 secondRank = rank(second);
    if (firstRank == 0 || secondRank == 0)
    {
        return std::nullopt;
    }
    return firstRank >= secondRank ? first : second;
}
/**
 * @brief 合并两个阶段的 uniform 并按 std140 布局。
 * @param vertex 顶点阶段扫描结果。
 * @param fragment 片元阶段扫描结果。
 * @param merged 输出合并后的声明（块内顺序）。
 * @param result 输出 uniform 成员。
 * @param totalBytes 输出块总字节数。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool layoutUniforms(const StageScan& vertex, const StageScan& fragment,
                    QList<MergedUniform>* merged, QList<WeUniform>* result, qint32* totalBytes,
                    QString* error)
{
    QHash<QByteArray, qsizetype> byName;
    for (const StageScan* stage : {&vertex, &fragment})
    {
        for (const Declaration& declaration : stage->uniforms)
        {
            const std::optional<WeValueType> type = valueTypeOf(declaration.type);
            if (!type.has_value())
            {
                setError(error, QStringLiteral("不支持的 uniform 类型：%1 %2")
                                    .arg(QString::fromUtf8(declaration.type),
                                         QString::fromUtf8(declaration.name)));
                return false;
            }
            // 数组长度来自 `\d{1,6}` 捕获，名字来自必选的标识符捕获，因此只需要卡上限
            if (declaration.arrayLength > kMaxUniformArrayLength)
            {
                setError(error, QStringLiteral("uniform 数组长度非法：%1")
                                    .arg(QString::fromUtf8(declaration.name)));
                return false;
            }
            const auto found = byName.constFind(declaration.name);
            if (found != byName.constEnd())
            {
                MergedUniform& existing = (*merged)[*found];
                if (existing.declaration.arrayLength != declaration.arrayLength)
                {
                    setError(error, QStringLiteral("uniform 在两个阶段的类型不一致：%1")
                                        .arg(QString::fromUtf8(declaration.name)));
                    return false;
                }
                if (existing.declaration.type != declaration.type)
                {
                    const std::optional<WeValueType> promoted =
                        promoteValueType(existing.type, *type);
                    if (!promoted.has_value())
                    {
                        setError(error, QStringLiteral("uniform 在两个阶段的类型不一致：%1")
                                            .arg(QString::fromUtf8(declaration.name)));
                        return false;
                    }
                    existing.type = *promoted;
                    existing.declaration.type = valueTypeName(*promoted);
                }
                if (existing.declaration.annotation.isEmpty())
                {
                    existing.declaration.annotation = declaration.annotation;
                }
                else
                {
                    // 两个阶段各带注解时补齐缺失的字段：默认值与材质键常只写在其中一个阶段
                    for (auto annotation = declaration.annotation.constBegin();
                         annotation != declaration.annotation.constEnd(); ++annotation)
                    {
                        if (!existing.declaration.annotation.contains(annotation.key()))
                        {
                            existing.declaration.annotation.insert(annotation.key(),
                                                                   annotation.value());
                        }
                    }
                }
                continue;
            }
            byName.insert(declaration.name, merged->size());
            merged->append({declaration, *type});
        }
    }

    qint32 offset = 0;
    for (const MergedUniform& entry : std::as_const(*merged))
    {
        WeUniform uniform;
        uniform.name = QString::fromUtf8(entry.declaration.name);
        uniform.materialKey =
            entry.declaration.annotation.value(QStringLiteral("material")).toString();
        uniform.type = entry.type;
        uniform.arrayLength = entry.declaration.arrayLength;
        uniform.defaults =
            parseShaderValue(entry.declaration.annotation.value(QStringLiteral("default")));
        const qint32 align = uniform.arrayLength > 0 ? 16 : baseAlign(entry.type);
        const qint64 size = uniform.arrayLength > 0
                                ? qint64{arrayStride(entry.type)} * uniform.arrayLength
                                : qint64{baseSize(entry.type)};
        offset = alignUp(offset, align);
        if (offset + size > rhi::kMaxUniformBytes)
        {
            setError(error, QStringLiteral("uniform 块超过 %1 字节").arg(rhi::kMaxUniformBytes));
            return false;
        }
        uniform.offset = offset;
        uniform.size = static_cast<qint32>(size);
        offset += uniform.size;
        result->append(uniform);
    }
    *totalBytes = alignUp(offset, 16);
    return true;
}
/**
 * @brief 生成 uniform 块声明。
 * @param merged 合并后的 uniform。
 * @return 块声明文本；没有 uniform 时为空。
 */
QByteArray uniformBlock(const QList<MergedUniform>& merged)
{
    if (merged.isEmpty())
    {
        return {};
    }
    QByteArray block("layout(std140, binding = 0) uniform WeParams\n{\n");
    for (const MergedUniform& entry : merged)
    {
        block += "    " + entry.declaration.type + ' ' + entry.declaration.name;
        if (entry.declaration.arrayLength > 0)
        {
            block += '[' + QByteArray::number(entry.declaration.arrayLength) + ']';
        }
        block += ";\n";
    }
    block += "};\n";
    return block;
}
/**
 * @brief 生成一个阶段的文件头。
 * @param extensions 源里收集到的 `#extension` 行（已去首尾空白、按出现顺序去重）。
 * @param defines combo 的 `#define` 行。
 * @param uniformBlockText 合并后的 uniform 块声明。
 * @return 头部文本：`#version 450` → 源里的 `#extension` → 兼容宏 → combo 定义 → uniform 块。
 * @note `#version` 必须是第一条指令，`#extension` 必须排在所有非预处理记号之前；源里原有的
 *       `#version` 已在 `preprocessConditionals()` 里丢弃，所以这里给出的版本号不会被重复声明。
 */
QByteArray stageHeader(const QList<QByteArray>& extensions, const QByteArray& defines,
                       const QByteArray& uniformBlockText)
{
    QByteArray header = QByteArrayLiteral("#version 450\n");
    for (const QByteArray& extension : extensions)
    {
        header += extension + '\n';
    }
    header += QByteArray(kCompatMacros);
    header += defines;
    header += uniformBlockText;
    return header;
}
/**
 * @brief 从采样器名取纹理槽号。
 * @param name 采样器名（`g_TextureN`）。
 * @return 槽号；不是 `g_Texture0..7` 时返回 -1。
 */
qint32 samplerSlot(const QByteArray& name)
{
    static const QByteArray kPrefix("g_Texture");
    if (!name.startsWith(kPrefix) || name.size() != kPrefix.size() + 1)
    {
        return -1;
    }
    const char digit = name.at(kPrefix.size());
    if (digit < '0' || digit >= '0' + rhi::kMaxTextureSlots)
    {
        return -1;
    }
    return digit - '0';
}
/**
 * @brief 生成一个阶段的采样器声明。
 * @param scan 扫描结果。
 * @param maxSlot 输出用到的最大槽号（只增不减）。
 * @param out 声明文本。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；采样器类型或名字不受支持时返回 false。
 */
bool samplerDeclarations(const StageScan& scan, qint32* maxSlot, QByteArray* out, QString* error)
{
    QSet<qint32> seen;
    for (const Declaration& declaration : scan.samplers)
    {
        const qint32 slot = samplerSlot(declaration.name);
        if (declaration.type != "sampler2D" || slot < 0 || declaration.arrayLength != 0)
        {
            setError(error, QStringLiteral("不支持的采样器：%1 %2")
                                .arg(QString::fromUtf8(declaration.type),
                                     QString::fromUtf8(declaration.name)));
            return false;
        }
        if (seen.contains(slot))
        {
            continue;
        }
        seen.insert(slot);
        *maxSlot = qMax(*maxSlot, slot);
        *out += "layout(binding = " + QByteArray::number(slot + 1) + ") uniform sampler2D " +
                declaration.name + ";\n";
    }
    return true;
}
/**
 * @brief 判断 varying 类型是否受支持（每个占一个 location）。
 * @param type 类型原文。
 * @return float / vec2 / vec3 / vec4 返回 true。
 */
bool isVaryingType(const QByteArray& type)
{
    return type == "float" || type == "vec2" || type == "vec3" || type == "vec4";
}
/**
 * @brief 给两个阶段的 varying 分配 location。
 * @param vertex 顶点阶段扫描结果。
 * @param fragment 片元阶段扫描结果。
 * @param order 输出：按 location 排列的 varying（两阶段并集）。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；类型不受支持、两阶段类型不一致或数量超过上限时返回 false。
 */
bool assignVaryings(const StageScan& vertex, const StageScan& fragment, QList<Declaration>* order,
                    QString* error)
{
    QHash<QByteArray, QByteArray> types;
    for (const StageScan* stage : {&vertex, &fragment})
    {
        for (const Declaration& declaration : stage->varyings)
        {
            if (!isVaryingType(declaration.type) || declaration.arrayLength != 0)
            {
                setError(error, QStringLiteral("不支持的 varying：%1 %2")
                                    .arg(QString::fromUtf8(declaration.type),
                                         QString::fromUtf8(declaration.name)));
                return false;
            }
            const auto found = types.constFind(declaration.name);
            if (found != types.constEnd())
            {
                if (*found != declaration.type)
                {
                    setError(error, QStringLiteral("varying 在两个阶段的类型不一致：%1")
                                        .arg(QString::fromUtf8(declaration.name)));
                    return false;
                }
                continue;
            }
            types.insert(declaration.name, declaration.type);
            order->append(declaration);
        }
    }
    if (order->size() > kMaxShaderVaryings)
    {
        setError(error, QStringLiteral("varying 超过 %1 个").arg(kMaxShaderVaryings));
        return false;
    }
    return true;
}
/**
 * @brief 生成顶点输入的赋值语句。
 * @param declaration attribute 声明。
 * @return 语句；不支持的类型返回空。
 */
QByteArray attributeAssignment(const Declaration& declaration)
{
    const QByteArray& name = declaration.name;
    const QByteArray& type = declaration.type;
    if (name == "a_Position")
    {
        if (type == "vec2")
        {
            return "    a_Position = mydock_clip;\n";
        }
        if (type == "vec3")
        {
            return "    a_Position = vec3(mydock_clip, 0.0);\n";
        }
        if (type == "vec4")
        {
            return "    a_Position = vec4(mydock_clip, 0.0, 1.0);\n";
        }
    }
    if (name == "a_TexCoord")
    {
        if (type == "vec2")
        {
            return "    a_TexCoord = mydock_corner;\n";
        }
        if (type == "vec3")
        {
            return "    a_TexCoord = vec3(mydock_corner, 0.0);\n";
        }
        if (type == "vec4")
        {
            return "    a_TexCoord = vec4(mydock_corner, 0.0, 0.0);\n";
        }
    }
    if (isVaryingType(type))
    {
        // 其余顶点输入（颜色、法线等）没有数据来源，按 0 填充
        return "    " + name + " = " + type + "(0.0);\n";
    }
    return {};
}
/**
 * @brief 生成 combo 宏定义。
 * @param combos combo 取值。
 * @param out 定义文本（按名字排序）。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；combo 名不是合法标识符时返回 false。
 */
bool comboDefines(const QHash<QString, qint32>& combos, QByteArray* out, QString* error)
{
    QStringList names = combos.keys();
    std::sort(names.begin(), names.end());
    for (const QString& name : std::as_const(names))
    {
        const QByteArray bytes = name.toUtf8();
        if (!detail::isIdentifier(bytes))
        {
            setError(error, QStringLiteral("combo 名不是合法标识符：%1").arg(name));
            return false;
        }
        *out += "#define " + bytes + ' ' + QByteArray::number(combos.value(name)) + '\n';
    }
    return true;
}

}  // namespace my_dock::wallpaper::scene::detail