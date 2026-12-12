/**
 * @file   RenderTypes.hpp
 * @brief  渲染硬件抽象层（rhi）的值类型：像素格式、资源描述、强类型句柄与绘制调用。
 *
 * @details
 * 与后端无关的场景渲染器（`SceneRenderer`）只经这些类型与 `RenderDevice` 交互：
 * - 资源一律用强类型句柄（`TextureHandle` / `TargetHandle` / `PipelineHandle` /
 * `BufferHandle`）表示， `id == 0`
 * 是无效句柄；具体后端在内部维护自己的资源表，调用方拿不到后端类型， 因此不需要也不允许
 * `dynamic_cast`；
 * - 着色器以规范化后的 GLSL 450 源码 + 反射信息（`ShaderProgram`）交给后端：目前唯一的
 *   实现是 Vulkan 后端，它用 glslang 编成 SPIR-V（OpenGL 后端没有实现）。
 *
 * @note
 * - 只依赖 QtCore / QtGui 的值类型（QSize、QColor、QByteArray），不出现任何 Vulkan / GL 头。
 * - 坐标约定：裁剪空间按 Vulkan（y 向下、深度 0..1）给出；`RenderDevice::readback()`
 *   统一输出自上而下的图像。
 */
#pragma once

#include <QByteArray>
#include <QColor>
#include <QList>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <array>

namespace my_dock::wallpaper::rhi
{
/// 单个纹理允许的最大边长：创意工坊内容不可信，超出即拒绝。
inline constexpr qint32 kMaxTextureEdge = 16384;

/// 一次绘制最多绑定的纹理槽数（WE 材质常见 g_Texture0..7）。
inline constexpr qint32 kMaxTextureSlots = 8;

/// 单个 uniform 块的最大字节数。
inline constexpr qsizetype kMaxUniformBytes = 16 * 1024;

/// 单个纹理最多 mip 级数（16384 边长对应 15 级，留一级余量）。
inline constexpr qint32 kMaxMipLevels = 16;

/**
 * @brief 纹理与渲染目标的像素格式。
 */
enum class PixelFormat : qint32
{
    Rgba8 = 0,  ///< 8 位 RGBA，未压缩
    Bc1 = 1,    ///< BC1（DXT1）块压缩，4×4 块 8 字节
    Bc3 = 2,    ///< BC3（DXT5）块压缩，4×4 块 16 字节
    R8 = 3,     ///< 单通道 8 位（遮罩）
    Rg8 = 4,    ///< 双通道 8 位
    Bc2 = 5,    ///< BC2（DXT3）块压缩，4×4 块 16 字节
    Bgra8 = 6   ///< 8 位 BGRA，未压缩（与 D3D11/DirectComposition 共享纹理的格式一致）
};

/**
 * @brief 混合模式（WE 材质的 blending 字段映射到这里）。
 */
enum class BlendMode : qint32
{
    Opaque = 0,       ///< 不混合
    Translucent = 1,  ///< 预乘 alpha 之外的普通 alpha 混合
    Additive = 2,     ///< 加色
    Normal = 3        ///< 预乘 alpha 混合
};

/**
 * @brief 纹理采样寻址。
 */
enum class AddressMode : qint32
{
    Clamp = 0,  ///< 边缘钳制
    Repeat = 1  ///< 重复
};

/**
 * @brief 强类型资源句柄模板：同一个 id 空间里不同资源种类不能互相赋值。
 * @tparam Tag 区分资源种类的空标签类型。
 */
template <typename Tag>
struct ResourceHandle
{
    quint32 id{0};  ///< 后端资源表里的编号；0 表示无效

    /// @brief 是否是有效句柄。
    constexpr bool isValid() const
    {
        return id != 0;
    }

    /// @brief 句柄相等比较。
    friend constexpr bool operator==(ResourceHandle lhs, ResourceHandle rhs)
    {
        return lhs.id == rhs.id;
    }

    /// @brief 句柄不等比较。
    friend constexpr bool operator!=(ResourceHandle lhs, ResourceHandle rhs)
    {
        return lhs.id != rhs.id;
    }
};

struct TextureTag;   ///< 纹理句柄标签
struct BufferTag;    ///< 顶点 / 索引缓冲句柄标签
struct TargetTag;    ///< 渲染目标句柄标签
struct PipelineTag;  ///< 管线句柄标签

using TextureHandle = ResourceHandle<TextureTag>;    ///< 纹理句柄
using TargetHandle = ResourceHandle<TargetTag>;      ///< 渲染目标句柄
using PipelineHandle = ResourceHandle<PipelineTag>;  ///< 管线句柄
using BufferHandle = ResourceHandle<BufferTag>;      ///< 顶点 / 索引缓冲句柄

/**
 * @brief 缓冲用途。
 */
enum class BufferKind : qint32
{
    Vertex = 0,  ///< 顶点缓冲
    Index = 1    ///< 16 位索引缓冲
};

/**
 * @brief 网格顶点布局的字节数：位置 2 + 贴图坐标 2 + 骨骼下标 4（各 4 字节）+ 骨骼权重 4。
 */
inline constexpr qint32 kSkinnedVertexBytes = 48;

/// 粒子顶点布局的字节数：位置 2 + 贴图坐标 2 + 顶点色 4（各 4 字节）。
inline constexpr qint32 kParticleVertexBytes = 32;

/**
 * @brief 纹理描述。
 */
struct TextureDesc
{
    QSize size;                               ///< 第 0 级 mip 的像素尺寸
    PixelFormat format{PixelFormat::Rgba8};   ///< 像素格式
    qint32 mipLevels{1};                      ///< mip 级数（至少 1）
    AddressMode address{AddressMode::Clamp};  ///< 寻址方式
    bool linearFilter{true};                  ///< true 线性过滤，false 最近邻
    /// true 时 data 只给第 0 级，其余 mipLevels-1 级由后端生成（仅 Rgba8）
    bool generateMipmaps{false};
};

/**
 * @brief 纹理数据：每级 mip 一段紧密排列的字节（块压缩格式按块行排列）。
 */
struct TextureData
{
    /**
     * @brief 每级 mip 的数据，下标即 mip 级别。
     * @note 长度有两种合法形式：`generateMipmaps == false` 时必须等于
     *       `TextureDesc::mipLevels`；`generateMipmaps == true` 时只能有第 0 级一项，
     *       其余 `mipLevels - 1` 级由后端生成。
     */
    QList<QByteArray> mips;
};

/**
 * @brief 着色器里的一个 uniform 成员（反射结果，std140 布局）。
 */
struct UniformMember
{
    QString name;      ///< 成员名（如 `g_Time`、`g_ModelViewProjectionMatrix`）
    qint32 offset{0};  ///< 在 uniform 块内的字节偏移
    qint32 size{0};    ///< 字节数
};

/**
 * @brief 规范化后的着色器程序：顶点 / 片元着色器源码 + 反射信息。
 * @note 由 `ShaderSource` 产出；源码已展开 combo 宏，绑定号显式写在 `layout(binding)` 里：
 *       binding 0 为唯一的 uniform 块，binding 1..kMaxTextureSlots 依次为纹理槽。
 */
struct ShaderProgram
{
    QString cacheKey;               ///< 缓存键（着色器名 + combo 组合），后端据此复用编译结果
    QByteArray vertexGlsl;          ///< 顶点着色器 GLSL 450
    QByteArray fragmentGlsl;        ///< 片元着色器 GLSL 450
    QList<UniformMember> uniforms;  ///< uniform 块成员
    qint32 uniformBlockBytes{0};    ///< uniform 块总字节数（std140 对齐后）
    qint32 textureSlotCount{0};     ///< 用到的纹理槽数
};

/**
 * @brief 管线描述（固定功能状态）。
 */
struct PipelineDesc
{
    BlendMode blend{BlendMode::Normal};            ///< 混合模式
    PixelFormat targetFormat{PixelFormat::Rgba8};  ///< 目标格式
    /// true 时管线读取 `kSkinnedVertexBytes` 的网格顶点布局（位置 / 贴图坐标 / 四骨骼索引与权重）；
    /// false 时顶点由着色器按 `gl_VertexIndex` 生成四边形
    bool meshInput{false};
    /// true 时管线读取 `kParticleVertexBytes` 的粒子顶点布局（位置 / 贴图坐标 / 顶点色）；
    /// 与 `meshInput` 互斥，两者都为 false 时是着色器生成顶点的四边形
    bool particleInput{false};
};

/**
 * @brief 一次绘制：四边形（顶点由着色器生成）、网格（顶点 / 索引缓冲）或粒子（顶点缓冲）。
 */
struct DrawCall
{
    PipelineHandle pipeline;  ///< 管线
    /// 纹理槽；无效句柄表示不绑定，后端改绑 1×1 不透明白色默认纹理（不是未定义采样）
    std::array<TextureHandle, kMaxTextureSlots> textures{};
    QByteArray uniformData;  ///< uniform 块内容，长度等于管线的 `uniformBlockBytes`
    /// 四边形绘制的顶点数 1..6；粒子绘制时是实际顶点数（6 的倍数）；网格绘制时忽略
    qint32 vertexCount{6};
    BufferHandle vertexBuffer;  ///< 顶点缓冲（网格或粒子）；无效时按四边形绘制
    BufferHandle indexBuffer;   ///< 网格索引缓冲（16 位）
    /// 网格索引个数；`vertexBuffer` 有效时为 0 表示按粒子顶点缓冲绘制
    /// （`vertexCount` 必须是 6 的倍数），大于 0 表示按网格索引绘制
    qint32 indexCount{0};
};
}  // namespace my_dock::wallpaper::rhi
