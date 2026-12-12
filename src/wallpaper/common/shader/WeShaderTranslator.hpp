/**
 * @file   WeShaderTranslator.hpp
 * @brief  Wallpaper Engine 着色器方言 → 规范化 GLSL 450：注解扫描、combo 求值、声明改写与
 *         std140 uniform 块布局。
 *
 * @details
 * WE 的 effect 着色器是带 HLSL 风格宏的旧式 GLSL：`uniform` 逐个声明并在行尾注释里带 JSON 注解
 * （默认值、材质参数名、combo），`attribute` / `varying` 声明顶点输入与插值量，`texSample2D`、
 * `mul`、`frac`、`saturate`、`CAST3` 等宏由宿主提供，combo 宏以 `// [COMBO] {...}` 注释声明默认值。
 * 本文件把它改写成 rhi 约定的 GLSL 450：
 * - 条件编译先按 combo 取值在 CPU 侧求值（`preprocessConditionals()`），只扫描生效的声明；
 * - 源里的 `#version` 丢弃、`#extension` 提到生成的 `#version 450` 之后（两者都必须是
 *   文件最前面的指令），`#define` 与 uniform 块排在它们后面；
 * - 非采样器 uniform 合并成 binding 0 的 std140 块（两个阶段共用同一份块声明）；
 * - `sampler2D g_TextureN` 改为 `layout(binding = N + 1)`；
 * - `varying` 按名字分配 location，顶点阶段声明两个阶段的并集；
 * - `attribute` 改为全局变量，由包装后的顶点 `main()` 按 `gl_VertexIndex` 生成全屏四边形填入；
 * - `gl_FragColor` 改为显式的片元输出。
 *
 * @note 纯 CPU 逻辑，只依赖 QtCore 与 rhi 值类型。源码来自不可信的创意工坊内容：长度、uniform
 *       块大小、数组长度都有上限，超出返回失败。
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <optional>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"

namespace my_dock::wallpaper::scene
{
/// uniform 数组允许的最大长度。
inline constexpr qint32 kMaxUniformArrayLength = 256;

/// 单个着色器阶段允许的最多 varying 数。
inline constexpr qint32 kMaxShaderVaryings = 16;

/**
 * @brief WE uniform 的值类型。
 */
enum class WeValueType : qint32
{
    Float = 0,  ///< float
    Int = 1,    ///< int / bool（std140 下按 32 位整数存放）
    Vec2 = 2,   ///< vec2
    Vec3 = 3,   ///< vec3
    Vec4 = 4,   ///< vec4
    Mat3 = 5,   ///< mat3（std140 下每列补齐到 vec4）
    Mat4 = 6    ///< mat4
};

/**
 * @brief 改写后 uniform 块里的一个成员。
 */
struct WeUniform
{
    QString name;         ///< uniform 名（如 `g_Speed`）
    QString materialKey;  ///< 注解里的 `material` 名（`constantshadervalues` 的键）
    WeValueType type{WeValueType::Float};  ///< 值类型
    qint32 arrayLength{0};                 ///< 数组长度；0 表示不是数组
    qint32 offset{0};                      ///< std140 偏移
    qint32 size{0};                        ///< 占用字节数（数组按 std140 元素步长累加）
    QList<qreal> defaults;                 ///< 注解里的默认值（分量展开）；没有默认值为空
};

/**
 * @brief 一个采样器槽的注解。
 */
struct WeSamplerInfo
{
    QString defaultTexture;  ///< 注解里的 `default` 纹理名（如 `util/noflow`）；没有为空
    QString combo;           ///< 注解里的 `combo`：该槽绑定了纹理时置 1 的 combo 名；没有为空
};

/**
 * @brief 从源码注释里扫出的注解（不看条件编译，覆盖全部分支）。
 */
struct WeShaderAnnotations
{
    QHash<QString, qint32> comboDefaults;   ///< `[COMBO]` 声明的 combo 默认值
    QHash<qint32, WeSamplerInfo> samplers;  ///< 纹理槽 → 采样器注解
};

/**
 * @brief 改写结果。
 */
struct WeProgram
{
    rhi::ShaderProgram program;     ///< 规范化后的着色器程序（含反射信息）
    QList<WeUniform> uniforms;      ///< uniform 块成员（含类型与默认值）
    QHash<QString, qint32> combos;  ///< 实际使用的 combo 取值
    bool usesTime{false};           ///< 生效代码里是否引用了 `g_Time` 或 `g_Frametime`
};

/**
 * @brief 扫描两个阶段源码里的 `[COMBO]` 注释与采样器注解。
 * @param vertex 顶点着色器源码（已展开 #include）。
 * @param fragment 片元着色器源码（已展开 #include）。
 * @return 注解；注释里的 JSON 无效时跳过该条。
 */
WeShaderAnnotations scanShaderAnnotations(const QByteArray& vertex, const QByteArray& fragment);

/**
 * @brief 把一对 WE 着色器改写成规范化 GLSL 450 程序。
 * @param name 着色器名（缓存键的一部分，如 `effects/shake`）。
 * @param vertex 顶点着色器源码（已展开 #include）。
 * @param fragment 片元着色器源码（已展开 #include）。
 * @param combos 最终的 combo 取值（默认值、材质与场景覆盖已合并）。
 * @param error 失败原因，可为 nullptr。
 * @return 程序；条件编译出错、出现不支持的 uniform 类型 / 采样器、同名 uniform 或 varying
 *         类型不一致、uniform 块超过 `rhi::kMaxUniformBytes` 或源码超过
 *         `kMaxShaderSourceBytes` 时返回 nullopt。
 */
std::optional<WeProgram> translateWeShader(const QString& name, const QByteArray& vertex,
                                           const QByteArray& fragment,
                                           const QHash<QString, qint32>& combos, QString* error);

/**
 * @brief 把材质 / 注解里的一个值展开成分量。
 * @param value 数字、布尔、`"a b c"` / `"a, b"` 形式的字符串，或带 `value` 的用户属性对象。
 * @return 分量；无法解析返回空列表。
 */
QList<qreal> parseShaderValue(const QJsonValue& value);

/**
 * @brief 按 uniform 的类型把分量写进 uniform 块。
 * @param uniform 成员（偏移与类型）。
 * @param values 分量；只给一个分量时广播到标量与向量的全部分量，矩阵与数组按分量依次写入，
 *        不足的分量保留块里原值。
 * @param block uniform 块。
 * @note 越出块的写入被忽略。
 */
void writeWeUniform(const WeUniform& uniform, const QList<qreal>& values, QByteArray* block);

/**
 * @brief 按名字写一个 uniform。
 * @param program 程序。
 * @param name uniform 名。
 * @param values 分量。
 * @param block uniform 块。
 * @return 程序里有该成员时返回 true。
 */
bool writeWeUniformByName(const WeProgram& program, const QString& name, const QList<qreal>& values,
                          QByteArray* block);
}  // namespace my_dock::wallpaper::scene
