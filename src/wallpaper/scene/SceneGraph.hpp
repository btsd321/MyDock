/**
 * @file   SceneGraph.hpp
 * @brief  场景图组装：从 SceneDocument + 模型 / 材质 json 得到 CPU 侧的可渲染图层列表。
 *
 * @details
 * - 文档里对象的顺序即绘制顺序；
 * - 变换按 parent 级联：`world(child) = world(parent) × local(child)`，
 *   `local = 平移(origin) × 旋转(angles，弧度，按 z、y、x 依次) × 缩放(scale)`；
 *   图层尺寸（size）不参与级联，只乘在本图层的单位四边形上；
 * - 可见性按 parent 级联：父对象不可见时子对象也不绘制；
 * - 混合模式取材质第一个 pass 的 `blending`；
 * - 场景坐标以像素为单位、y 轴朝上（原点在构图左下角），与 WE 编辑器一致。
 * 模型 json 的 `puppet` 字段引用骨骼动画模型（models/*_puppet.mdl），解析成功后挂在
 * `SceneLayer::puppet` 上供渲染器做蒙皮；缺失或解析失败按普通图片图层绘制并记日志。
 * 粒子、文字、光源、音频与未识别对象跳过并记日志；全屏 / 直通模型（后处理层）与引用
 * `_rt_` 渲染目标纹理的材质跳过；对象上启用的 effect 原样带到 `SceneLayer::effects`，
 * 由渲染器规划执行。
 *
 * @note 纯 CPU 逻辑，只依赖 QtCore / QtGui 值类型与格式层，不需要渲染设备即可单测。
 */
#pragma once

#include <QByteArray>
#include <QColor>
#include <QList>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <functional>
#include <memory>
#include <optional>

#include <QMatrix4x4>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/format/MdlFile.hpp"
#include "wallpaper/format/ParticleDocument.hpp"
#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/format/TexFile.hpp"

namespace my_dock::wallpaper::scene
{
/// GIF 帧的最短显示时长（毫秒）：时长为 0 或更短的帧按此时长播放。
inline constexpr qreal kMinAnimationFrameMs = 20.0;

/// 按包内相对路径读资源（模型 / 材质 / 纹理 / puppet 模型）的回调；找不到返回 nullopt。
using AssetReader = std::function<std::optional<QByteArray>(const QString& path)>;

/**
 * @brief 一个可渲染图层。
 */
struct SceneLayer
{
    qint32 objectId{0};       ///< 场景对象 id
    QString name;             ///< 对象名
    QString texturePath;      ///< 基础纹理的资源路径（`materials/xxx.tex`）
    QMatrix4x4 transform;     ///< 级联后的世界变换（不含图层尺寸）
    QSizeF size;              ///< 图层尺寸（像素）；空表示取纹理图像尺寸
    QColor color{Qt::white};  ///< 颜色乘子（rgb）
    qreal alpha{1.0};         ///< 透明度 0..1
    rhi::BlendMode blend{rhi::BlendMode::Translucent};  ///< 混合模式
    /// 骨骼动画模型（`models/*_puppet.mdl`）；为空时按普通图片图层绘制
    std::shared_ptr<const format::MdlFile> puppet;
    /// 粒子 preset；为空时不是粒子图层（`texturePath` 此时指向雪碧图纹理）
    std::shared_ptr<const format::ParticlePreset> particle;
    format::ParticleInstanceOverride particleInstance;  ///< 粒子实例覆盖（仅粒子图层）
    qint32 spriteFrames{1};       ///< 粒子雪碧图的帧数（来自 `.tex-json`，缺省 1 帧）
    qreal spriteFrameRatio{1.0};  ///< 粒子单帧的高/宽（来自 `.tex-json`，缺省按正方形）
    QList<format::SceneAnimationLayer>
        animationLayers;                 ///< 动画层（按文档顺序叠加，语义见 PuppetAnimator）
    bool hasEffects{false};              ///< 对象上是否挂了启用的 effect
    QList<format::SceneEffect> effects;  ///< 对象上启用的 effect（按文档顺序），供渲染器规划执行
};

/**
 * @brief 组装结果。
 */
struct SceneGraph
{
    QSize sceneSize;           ///< 构图尺寸（正交投影宽高）；文档未给出时为空
    QColor clearColor;         ///< 清屏色
    bool clearEnabled{true};   ///< 是否清屏
    QList<SceneLayer> layers;  ///< 图层（绘制顺序）
    QStringList skipped;       ///< 被跳过的对象与原因（`#id 名称：原因`）
};

/**
 * @brief 把材质的 `blending` 原文映射成混合模式。
 * @param blending 原文（大小写不敏感）。
 * @return `translucent` → Translucent；`additive` → Additive；`normal` / `disabled` /
 *         `opaque` → Opaque（WE 的 normal 表示直接覆盖）；其他值按 Translucent 处理。
 */
rhi::BlendMode blendModeFromMaterial(const QString& blending);

/**
 * @brief 把材质纹理槽里的名字解析成资源路径。
 * @param name 纹理名（如 `1`、`masks/foo`、`materials/x.tex`）。
 * @return `materials/<name>.tex`；已带 `.tex` 扩展名的原样返回；`_rt_` 开头的渲染目标纹理
 *         与空名返回空串。
 */
QString texturePathForName(const QString& name);

/**
 * @brief 计算一个对象的本地变换。
 * @param object 场景对象。
 * @return `平移(origin) × 旋转(angles) × 缩放(scale)`。
 */
QMatrix4x4 localTransform(const format::SceneObject& object);

/**
 * @brief 组装场景图。
 * @param document 已解析的 scene.json。
 * @param reader 读模型 / 材质 / 粒子 preset / 纹理 `.tex-json` / puppet 模型的回调。
 * @return 场景图；单个对象的模型或材质缺失、解析失败只跳过该对象并记入 `skipped`；
 *         模型声明的 puppet 缺失或解析失败时该图层仍保留（按静态贴图绘制），只记日志。
 */
SceneGraph buildSceneGraph(const format::SceneDocument& document, const AssetReader& reader);

/**
 * @brief 计算「等比铺满 + 居中裁切」的正交投影。
 * @param sceneSize 场景构图尺寸（像素，y 轴朝上、原点在左下角）。
 * @param targetSize 输出像素尺寸。
 * @return 场景坐标 → 裁剪空间的矩阵：按较大的缩放比铺满目标，超出部分在两侧对称裁掉；
 *         裁剪空间按 rhi 约定（y 向下、深度 0..1），场景顶边映射到 y = -1。
 *         任一尺寸为空时返回单位矩阵。
 */
QMatrix4x4 coverProjection(const QSizeF& sceneSize, const QSize& targetSize);

/**
 * @brief 把输出尺寸的纹理上限换算成场景坐标下的上限。
 * @param sceneSize 场景构图尺寸（像素）。
 * @param limit 输出帧尺寸（像素）；空表示不限制。
 * @return 铺满同一输出帧时，场景里全屏图层的四边形实际按 `limit * coverScale` 光栅化，
 *         返回按该比例换算到场景坐标的尺寸（每边至少 1、至多 `rhi::kMaxTextureEdge`）；
 *         宽高比一致时等于 `limit`，否则两轴都不小于 `limit`；`sceneSize` 或 `limit` 为空时
 *         原样返回 `limit`。
 * @note `coverProjection()` 等比放大后居中裁切，宽高比不同时裁切方向上的四边形比输出帧大，
 *       纹理若只按输出帧尺寸准备，该方向上的采样密度会低于 1:1。
 */
QSize coverTextureLimit(const QSizeF& sceneSize, const QSize& limit);

/**
 * @brief 按场景时间选 GIF 帧。
 * @param frames 帧表（`TexFile::frames`）。
 * @param timeMs 场景时间（毫秒）；负数按 0 处理。
 * @return 帧下标；按各帧时长（至少 `kMinAnimationFrameMs`）首尾循环。帧表为空返回 -1。
 */
qsizetype animationFrameIndex(const QList<format::TexFrame>& frames, qint64 timeMs);
}  // namespace my_dock::wallpaper::scene