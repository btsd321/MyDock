/**
 * @file   FormatLimits.hpp
 * @brief  解析创意工坊文件时的硬上限：条目数、路径长度、解压后大小、纹理尺寸、模型网格规模。
 *
 * @details 所有解析器共用这一份上限，超出即判定文件损坏或恶意，返回失败而不是尝试分配。
 *
 * @note 上限按本机实测的大型场景（数十 MB pkg、4096² 纹理、8 千骨级别的普通模型用不到）留出
 *       数倍余量。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::wallpaper::format
{
/// PKG 最多条目数。
inline constexpr qint32 kMaxPkgEntries = 65536;

/// PKG magic / 条目路径的最大长度（字节）。
inline constexpr qint32 kMaxPkgPathBytes = 1024;

/// 单个 PKG 条目解压后的最大字节数（512 MiB）。
inline constexpr qint64 kMaxPkgEntryBytes = qint64{512} * 1024 * 1024;

/// 单个 LZ4 块解压后的最大字节数（与条目上限相同）。
inline constexpr qint64 kMaxLz4BlockBytes = kMaxPkgEntryBytes;

/// TEX 纹理的最大边长。
inline constexpr qint32 kMaxTexEdge = 16384;

/// TEX 最多 mip 级数。
inline constexpr qint32 kMaxTexMipLevels = 16;

/// TEX 最多图像（GIF 帧 / 数组层）数。
inline constexpr qint32 kMaxTexImages = 4096;

/// TEX 头里 magic 字符串的最大长度（`TEXV0005` 等，8 字符 + NUL）。
inline constexpr qint32 kMaxTexMagicBytes = 16;

/// JSON 文档（scene.json / 材质 / effect）的最大字节数。
inline constexpr qint64 kMaxJsonDocumentBytes = qint64{32} * 1024 * 1024;

/// 场景对象树的最大对象数。
inline constexpr qint32 kMaxSceneObjects = 4096;

/// 一个材质文件最多的 pass 数；effect 的 pass 另有上限（`scene::kMaxEffectPasses`）。
inline constexpr qint32 kMaxMaterialPasses = 64;

/// 一个 effect 文件解析时最多接受的 pass 数：解析期挡住恶意文件，实际可用的 pass 数由 `EffectChain`
/// 判定。
inline constexpr qint32 kMaxParsedEffectPasses = 64;

/// puppet 模型（`.mdl`）的最大顶点数：三角形索引是 uint16，超过它就没人能引用。
inline constexpr qint32 kMaxMdlVertices = 65536;

/// puppet 模型的最大三角形数。
inline constexpr qint32 kMaxMdlTriangles = 1 << 21;

/// puppet 模型的最大骨骼数。
inline constexpr qint32 kMaxMdlBones = 256;

/// puppet 模型单条动画的最大帧数。
inline constexpr qint32 kMaxMdlFrames = 65536;

/// puppet 模型声明的最大动画数。
inline constexpr qint32 kMaxMdlAnimations = 64;

/// puppet 模型的材质路径 / 骨骼名 / 动画名的最大字节数。
inline constexpr qint32 kMaxMdlNameBytes = 1024;

/// 一个粒子系统的最大粒子数（本机样本 20，WE 内置示例最高 25000，上限取到 32768）。
inline constexpr qint32 kMaxParticles = 32768;

/// 单个发射器每秒最多生成的粒子数；超过按此值钳制，避免不可信的 rate 拖死加载线程。
inline constexpr qreal kMaxParticleRate = 4096.0;

/// 一个粒子系统最多的发射器数。
inline constexpr qint32 kMaxParticleEmitters = 16;

/// 一个粒子系统最多的初始化器 / 算子条目数（两者各自计数）。
inline constexpr qint32 kMaxParticleItems = 64;
}  // namespace my_dock::wallpaper::format
