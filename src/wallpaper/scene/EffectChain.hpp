/**
 * @file   EffectChain.hpp
 * @brief  场景对象 effect 链的 CPU 侧规划：读 effect.json → 材质 → 着色器，求出每个 pass 的
 *         着色器程序、纹理槽来源、输出目标与 uniform 初值。
 *
 * @details
 * 一个 effect 由若干 pass 组成，按 effect.json 的 `passes` 顺序执行：
 * - 纹理槽来源的优先级：effect pass 的 `bind` → 场景对象该 pass 的 `textures` → 材质 pass 的
 *   `textures` → 槽 0 取本 effect 链上最近一次输出 → 采样器注解的 `default` 纹理 → 不绑定；
 * - `previous` 指本 effect 的输入（上一个 effect 的输出，第一个 effect 为图层原图）；
 *   `_rt_` 开头的名字必须是本 effect 在 `fbos` 里声明的 FBO；
 * - `target` 为空的 pass 写入链上的乒乓目标并成为新的链输出；`target` 为 FBO 名的 pass 写入该
 *   FBO，其输出同样成为新的链输出。最后的链输出即该 effect 的结果；
 * - combo 取值：着色器 `[COMBO]` 默认值 → 材质 `combos` → 场景对象 pass 的 `combos`；采样器注解
 *   带 `combo` 的槽显式绑定了纹理时该 combo 置 1，否则在未显式给出时置 0；
 * - uniform 初值：注解 `default` → 材质 `constantshadervalues` → 场景对象 pass 的
 *   `constantshadervalues`（键为注解的 `material` 名或 uniform 名）。内置量（`g_Time`、
 *   `g_TextureNResolution`、矩阵等）由渲染器每帧写入；
 * - effect pass 一律按不混合（Opaque）写入目标。
 *
 * @note 纯 CPU 逻辑，不需要渲染设备即可单测。输入来自不可信的创意工坊内容：pass 数、FBO 数与
 *       缩小倍数都有上限，超出即判定该 effect 失败。
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <array>
#include <optional>

#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/scene/SceneGraph.hpp"
#include "wallpaper/scene/WeShaderTranslator.hpp"
#include "wallpaper/scene/rhi/RenderTypes.hpp"

namespace my_dock::wallpaper::scene
{
/// 一个 effect 允许的最多 pass 数。
inline constexpr qint32 kMaxEffectPasses = 16;

/// 一个 effect 允许声明的最多 FBO 数。
inline constexpr qint32 kMaxEffectFbos = 8;

/// FBO 相对分辨率的最大缩小倍数。
inline constexpr qint32 kMaxEffectFboScale = 16;

/// 一个图层最多执行的 effect 数。
inline constexpr qint32 kMaxLayerEffects = 16;

/**
 * @brief 纹理槽的来源种类。
 */
enum class EffectInputKind : qint32
{
    None = 0,      ///< 不绑定（采样 1×1 不透明白）
    Previous = 1,  ///< 本 effect 的输入
    Current = 2,   ///< 本 effect 链上最近一次输出
    Fbo = 3,       ///< 本 effect 声明的 FBO
    Asset = 4      ///< 纹理资源
};

/**
 * @brief 一个纹理槽的来源。
 */
struct EffectInput
{
    EffectInputKind kind{EffectInputKind::None};  ///< 种类
    QString fbo;                                  ///< FBO 名（仅 Fbo）
    QStringList assetPaths;                       ///< 资源候选路径，按顺序尝试（仅 Asset）
};

/**
 * @brief 一个 pass 的执行计划。
 */
struct EffectPassPlan
{
    WeProgram program;                                        ///< 改写后的着色器程序
    std::array<EffectInput, rhi::kMaxTextureSlots> inputs{};  ///< 纹理槽来源
    QString target;           ///< 输出 FBO 名；空表示写入链上的乒乓目标
    QByteArray baseUniforms;  ///< uniform 块初值（默认值与常量覆盖已写入，内置量未写）
};

/**
 * @brief effect 声明的一个 FBO。
 */
struct EffectFboPlan
{
    QString name;     ///< FBO 名
    qint32 scale{1};  ///< 相对图层目标的缩小倍数（1..kMaxEffectFboScale）
};

/**
 * @brief 一个 effect 的执行计划。
 */
struct EffectPlan
{
    qint32 id{0};                  ///< 场景里的 effect id
    QString file;                  ///< effect json 路径
    QList<EffectFboPlan> fbos;     ///< 中间 FBO
    QList<EffectPassPlan> passes;  ///< pass（执行顺序）
    bool usesTime{false};          ///< 是否有 pass 的生效代码引用 `g_Time`
};

/**
 * @brief 着色器改写结果的缓存（按 `programCacheKey()` 区分 combo 取值）。
 */
struct WeProgramCache
{
    QHash<QString, WeProgram> programs;  ///< 缓存键 → 改写结果
    QHash<QString, QString> failures;    ///< 缓存键 → 失败原因
};

/**
 * @brief 规划一个 effect。
 * @param effect 场景对象上的 effect（含各 pass 的覆盖参数）。
 * @param reader 读资源的回调；effect 引用的相对路径先按原样读，读不到再加上 effect 所在目录
 *        （WE 内置 effect 的材质与着色器放在 `effects/<名字>/` 下）。
 * @param cache 改写结果缓存，可为 nullptr。
 * @param error 失败原因，可为 nullptr。
 * @return 计划；effect / 材质 / 着色器缺失或无法解析、pass 不是材质 pass、超过上限、引用未声明的
 *         渲染目标或 pass 读写同一个目标时返回 nullopt。
 */
std::optional<EffectPlan> planEffect(const format::SceneEffect& effect, const AssetReader& reader,
                                     WeProgramCache* cache, QString* error);
}  // namespace my_dock::wallpaper::scene
