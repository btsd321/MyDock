/**
 * @file   ShaderSource.hpp
 * @brief  着色器源码规范化：内置图层 / 网格着色器、#include 展开、combo 宏注入与 std140 uniform
 * 布局计算。
 *
 * @details
 * 两个后端共用同一份规范化 GLSL 450：显式 `layout(binding)`、std140 uniform 块（binding 0）、
 * 组合采样器（binding 1..kMaxTextureSlots）。本文件提供：
 * - `layerProgram()`：基础图层使用的内置顶点 / 片元着色器（顶点由 `gl_VertexIndex` 生成四边形）；
 * - `meshProgram()`：网格绘制使用的顶点着色器（读顶点缓冲的位置 / 贴图坐标 /
 * 四骨骼索引与权重），片元与基础图层相同；
 * - `particleProgram()`：粒子绘制使用的顶点 / 片元着色器（读位置 / 贴图坐标 / 顶点色，
 * 片元按顶点色乘纹理）；
 * - `expandIncludes()`：把带 `#include` 的源码展开成单文件文本；
 * - `layoutStd140()`：按 std140 规则计算 uniform 成员的偏移与块大小，写入反射信息。
 *
 * @note 纯 CPU 逻辑，只依赖 QtCore 与 rhi 值类型，不需要渲染设备即可单测。
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <functional>
#include <optional>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"

namespace my_dock::wallpaper::scene
{
/// #include 展开允许的最大嵌套深度。
inline constexpr qint32 kMaxIncludeDepth = 8;

/// 展开后着色器源码允许的最大字节数。
inline constexpr qsizetype kMaxShaderSourceBytes = 1024 * 1024;

/**
 * @brief uniform 成员的 GLSL 类型。
 */
enum class UniformType : qint32
{
    Float = 0,  ///< float
    Int = 1,    ///< int
    Vec2 = 2,   ///< vec2
    Vec3 = 3,   ///< vec3
    Vec4 = 4,   ///< vec4
    Mat4 = 5    ///< mat4
};

/**
 * @brief 一个待布局的 uniform 声明。
 */
struct UniformDecl
{
    QString name;                          ///< 成员名
    UniformType type{UniformType::Float};  ///< 成员类型
    qint32 count{1};                       ///< 数组元素个数（1 表示标量 / 非数组）
};

/**
 * @brief std140 布局结果。
 */
struct Std140Layout
{
    QList<rhi::UniformMember> members;  ///< 成员偏移与大小，顺序与声明一致
    qint32 totalBytes{0};               ///< 块总字节数（按 16 字节对齐）
};

/// 按名字取 #include 内容的回调；找不到返回 nullopt。
using IncludeResolver = std::function<std::optional<QByteArray>(const QString& name)>;

/**
 * @brief 按 std140 规则计算 uniform 块布局。
 * @param decls 成员声明（按块内顺序）。
 * @param error 失败原因，可为 nullptr。
 * @return 布局；成员重名、名字为空或总大小超过 `rhi::kMaxUniformBytes` 时返回 nullopt。
 */
std::optional<Std140Layout> layoutStd140(const QList<UniformDecl>& decls, QString* error);

/**
 * @brief 展开源码里的 `#include "name"` / `#include <name>`。
 * @param source 原始源码。
 * @param resolver 按名字取被包含文件内容的回调。
 * @param error 失败原因，可为 nullptr。
 * @return 展开后的源码；包含文件缺失、嵌套超过 `kMaxIncludeDepth` 或结果超过
 *         `kMaxShaderSourceBytes` 时返回 nullopt。
 */
std::optional<QByteArray> expandIncludes(const QByteArray& source, const IncludeResolver& resolver,
                                         QString* error);

/**
 * @brief 生成着色器程序的缓存键。
 * @param name 着色器名（调用方负责带上 effect 目录，保证同名不同源的着色器不共用缓存）。
 * @param combos combo 取值。
 * @return `名字|COMBO=值|...`，combo 按名字排序；combo 名不是合法标识符时该段按
 *         `|长度:原文=值` 编码，保证不同的 combo 集合不会拼出同一个键。
 */
QString programCacheKey(const QString& name, const QHash<QString, qint32>& combos);

/**
 * @brief 网格（puppet）的内置着色器：顶点读 kSkinnedVertexBytes 布局的顶点缓冲（位置 / 贴图坐标 /
 *        四骨骼索引与权重），按 g_Bones 里的蒙皮矩阵做四骨加权；片元与基础图层相同。
 * @param premultipliedOutput true 时输出预乘 alpha。
 * @param boneCapacity 蒙皮矩阵数组的容量（按每根骨骼一个 mat4 分配 uniform 空间；钳在
 *        kMaxMeshBones 以内，超出部分不参与蒙皮）。
 * @return 着色器程序。
 */
rhi::ShaderProgram meshProgram(bool premultipliedOutput, qint32 boneCapacity);

/// 网格蒙皮矩阵数组的容量上限（每根骨骼一个 mat4，64 根即 4 KiB uniform）。
inline constexpr qint32 kMaxMeshBones = 64;

/**
 * @brief 粒子的内置着色器：顶点读 `kParticleVertexBytes` 布局（位置 / 贴图坐标 / 顶点色），
 *        片元把顶点色乘到纹理上；预乘输出路径按纹理 alpha 再乘一次，非预乘路径交给混合状态。
 * @param premultipliedOutput true 时输出预乘 alpha。
 * @return 着色器程序。
 * @note uniform 块与基础图层相同（只有 `g_ModelViewProjectionMatrix` 被顶点阶段使用）；
 *       顶点色由调用方按直通颜色给出（不预乘）。
 */
rhi::ShaderProgram particleProgram(bool premultipliedOutput);

/**
 * @brief 基础图层的内置着色器：顶点按 gl_VertexIndex 生成单位四边形，片元输出
 *        纹理 × 颜色乘子 × alpha。
 * @param premultipliedOutput true 时片元输出预乘 alpha（配合 `BlendMode::Normal`），
 *        false 时输出非预乘颜色（配合 `Translucent` / `Additive`）。
 * @return 着色器程序；uniform 块依次是 `g_ModelViewProjectionMatrix`（mat4）、
 *         `g_Color`（vec4，rgb 为颜色乘子、a 为透明度）、`g_UvRect`（vec4，xy 偏移、zw 缩放），
 *         纹理槽 0 绑定 `g_Texture0`。
 */
rhi::ShaderProgram layerProgram(bool premultipliedOutput);
}  // namespace my_dock::wallpaper::scene
