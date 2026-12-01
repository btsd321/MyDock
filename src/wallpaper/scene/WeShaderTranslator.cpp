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
 *   的 (0, 0) 对应目标第 0 行第 0 列，因此 pass 之间纹理方向保持一致。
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

#include "wallpaper/scene/ShaderPreprocessor.hpp"
#include "wallpaper/scene/ShaderSource.hpp"
#include "wallpaper/scene/WeShaderTranslator.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
/// 用户属性对象（`{"value": ...}`）的最大解包层数。
constexpr qint32 kMaxValueUnwrapDepth = 4;

/// 一个值最多展开的分量数（mat4）。
constexpr qsizetype kMaxValueComponents = 16;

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
 * @brief 一条变量声明（uniform / varying / attribute）。
 */
struct Declaration
{
    QByteArray qualifier;    ///< `uniform` / `varying` / `attribute`
    QByteArray type;         ///< 类型原文
    QByteArray name;         ///< 变量名
    qint32 arrayLength{0};   ///< 数组长度；0 表示不是数组
    QJsonObject annotation;  ///< 行尾注释里的 JSON 注解；没有为空
};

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

/**
 * @brief 尝试把一行解析成声明。
 * @param line 一行源码（块注释已由 `maskBlockComments()` 遮成空格，行注释保留）。
 * @param declaration 成功时写入声明。
 * @param malformed 以限定词开头却不符合单行单声明形式时置 true。
 * @return 是声明返回 true。
 */
bool parseDeclaration(const QByteArray& line, Declaration* declaration, bool* malformed)
{
    *malformed = false;
    const QByteArray trimmed = line.trimmed();
    qsizetype wordEnd = 0;
    while (wordEnd < trimmed.size() && isIdentChar(trimmed.at(wordEnd)))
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
        declaration->annotation = parseAnnotation(trimmed.mid(commentAt + 2));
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
        declaration->annotation = parseAnnotation(block);
    }
    return true;
}

/**
 * @brief 一个阶段的扫描结果。
 */
struct StageScan
{
    QList<QByteArray> body;         ///< 去掉声明行与 `#extension` 行后的源码行
    QList<QByteArray> extensions;   ///< 源里的 `#extension` 行（已去首尾空白、按出现顺序去重）
    QList<Declaration> uniforms;    ///< 非采样器 uniform
    QList<Declaration> samplers;    ///< 采样器 uniform
    QList<Declaration> varyings;    ///< varying
    QList<Declaration> attributes;  ///< attribute
};

/**
 * @brief 扫描一个已求值条件编译的阶段源码。
 * @param source 源码。
 * @param stage 阶段名（错误信息用）。
 * @param out 扫描结果。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；出现无法改写的声明时返回 false。
 * @note 声明识别前先把块注释遮成空格（见 `maskBlockComments()`），跨行块注释里的声明不会被
 *       当成生效代码；`#extension` 行单独收集，由调用方提到 `#version` 之后。
 */
bool scanStage(const QByteArray& source, const QString& stage, StageScan* out, QString* error)
{
    const QList<QByteArray> lines = source.split('\n');
    QSet<QByteArray> seenExtensions;
    bool inBlockComment = false;
    for (qsizetype index = 0; index < lines.size(); ++index)
    {
        const QByteArray code = maskBlockComments(lines.at(index), &inBlockComment);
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
            out->body.append(QByteArray());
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
        const qsizetype declarationAt = lines.at(index).indexOf(trimmed);
        out->body.append(declarationAt > 0 ? lines.at(index).left(declarationAt) : QByteArray());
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
 * @brief 合并后的 uniform（两个阶段的并集）。
 */
struct MergedUniform
{
    Declaration declaration;               ///< 声明（类型原文用于输出块声明）
    WeValueType type{WeValueType::Float};  ///< 值类型
};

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
        if (!isIdentifier(bytes))
        {
            setError(error, QStringLiteral("combo 名不是合法标识符：%1").arg(name));
            return false;
        }
        *out += "#define " + bytes + ' ' + QByteArray::number(combos.value(name)) + '\n';
    }
    return true;
}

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
            const QByteArray line = maskBlockComments(rawLine, &inBlockComment).trimmed();
            if (line.startsWith("//"))
            {
                const QByteArray comment = line.mid(2).trimmed();
                if (!comment.startsWith("[COMBO]"))
                {
                    continue;
                }
                const QJsonObject object = parseAnnotation(comment.mid(7));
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
            if (!parseDeclaration(line, &declaration, &malformed) ||
                declaration.qualifier != "uniform" || !declaration.type.startsWith("sampler"))
            {
                continue;
            }
            const qint32 slot = samplerSlot(declaration.name);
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
        setError(error, QStringLiteral("着色器源码超过 %1 字节").arg(kMaxShaderSourceBytes));
        return std::nullopt;
    }
    QByteArray defines;
    if (!comboDefines(combos, &defines, error))
    {
        return std::nullopt;
    }
    QString stageError;
    const std::optional<QByteArray> vertexActive =
        preprocessConditionals(vertex, combos, &stageError);
    if (!vertexActive.has_value())
    {
        setError(error, QStringLiteral("%1.vert 条件编译失败：%2").arg(name, stageError));
        return std::nullopt;
    }
    const std::optional<QByteArray> fragmentActive =
        preprocessConditionals(fragment, combos, &stageError);
    if (!fragmentActive.has_value())
    {
        setError(error, QStringLiteral("%1.frag 条件编译失败：%2").arg(name, stageError));
        return std::nullopt;
    }

    StageScan vertexScan;
    StageScan fragmentScan;
    if (!scanStage(*vertexActive, name + QStringLiteral(".vert"), &vertexScan, error) ||
        !scanStage(*fragmentActive, name + QStringLiteral(".frag"), &fragmentScan, error))
    {
        return std::nullopt;
    }

    WeProgram result;
    QList<MergedUniform> merged;
    qint32 blockBytes = 0;
    if (!layoutUniforms(vertexScan, fragmentScan, &merged, &result.uniforms, &blockBytes, error))
    {
        return std::nullopt;
    }
    QList<Declaration> varyings;
    if (!assignVaryings(vertexScan, fragmentScan, &varyings, error))
    {
        return std::nullopt;
    }
    qint32 maxSlot = -1;
    QByteArray vertexSamplers;
    QByteArray fragmentSamplers;
    if (!samplerDeclarations(vertexScan, &maxSlot, &vertexSamplers, error) ||
        !samplerDeclarations(fragmentScan, &maxSlot, &fragmentSamplers, error))
    {
        return std::nullopt;
    }

    // 两个阶段共用 uniform 块与 combo 定义，但 `#extension` 只属于声明它的那个阶段
    const QByteArray stageDefines = uniformBlock(merged);
    const QByteArray vertexHeader = stageHeader(vertexScan.extensions, defines, stageDefines);
    const QByteArray fragmentHeader = stageHeader(fragmentScan.extensions, defines, stageDefines);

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
        const QByteArray assignment = attributeAssignment(attribute);
        if (assignment.isEmpty() || attribute.arrayLength != 0)
        {
            setError(error, QStringLiteral("不支持的顶点输入：%1 %2")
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
        replaceIdentifier(fragmentScan.body.join('\n'), "gl_FragColor", "mydock_FragColor");
    fragmentOut += fragmentBody;
    fragmentOut += '\n';

    if (vertexOut.size() > kMaxShaderSourceBytes || fragmentOut.size() > kMaxShaderSourceBytes)
    {
        setError(error, QStringLiteral("着色器改写后超过 %1 字节").arg(kMaxShaderSourceBytes));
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
    const QByteArray vertexCode = maskComments(vertexBody);
    const QByteArray fragmentCode = maskComments(fragmentBody);
    result.usesTime = containsIdentifier(vertexCode, "g_Time") ||
                      containsIdentifier(fragmentCode, "g_Time") ||
                      containsIdentifier(vertexCode, "g_Frametime") ||
                      containsIdentifier(fragmentCode, "g_Frametime");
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
    const qint32 components = componentCount(uniform.type);
    if (uniform.arrayLength > 0)
    {
        // 数组：按元素依次填，元素步长按 std140，元素内分量按类型排（mat3 每列补齐到 16 字节）
        const qint32 stride = arrayStride(uniform.type);
        const qsizetype count =
            qMin<qsizetype>(values.size(), qint64{uniform.arrayLength} * components);
        for (qsizetype index = 0; index < count; ++index)
        {
            const qsizetype element = index / components;
            const qsizetype component = index % components;
            writeComponent(integer, values.at(index),
                           base + element * stride + componentOffset(uniform.type, component));
        }
        return;
    }
    if (uniform.type == WeValueType::Mat3 || uniform.type == WeValueType::Mat4)
    {
        // 列主序；mat3 每列 vec3 补齐到 16 字节，mat4 的 16 个分量紧密排列
        for (qsizetype index = 0; index < qMin<qsizetype>(values.size(), components); ++index)
        {
            writeComponent(false, values.at(index), base + componentOffset(uniform.type, index));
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
