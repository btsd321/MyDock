/**
 * @file   PuppetAnimator.hpp
 * @brief  puppet 骨骼动画求值：动画关键帧 → 每骨局部姿势 → 世界矩阵 → 蒙皮矩阵。
 *
 * @details
 * 姿势口径（与 WE 的骨骼动画一致，参考 apolline-scene 的 `puppet/pose.rs` 的公开实现）：
 * - 每根骨骼的姿势是**相对父级**的：平移（像素）+ 绕视线轴旋转（弧度）+ 缩放；
 * - `MDLS` 里存的 rest 矩阵也是相对父级的绑定姿势，取出平移 / 旋转 / 缩放后与动画关键帧同口径；
 * - 一条动画在某一时刻的姿势是对关键帧做线性插值（位置、角度、缩放各自插值）；
 * - `animationlayers` 按文档顺序叠加：`additive == false` 时按 `blend` 覆盖下层，
 *   `additive == true` 时把「相对 rest 的变化」按 `blend` 叠加到下层；
 * - 世界矩阵自根往叶级联：`world(bone) = world(parent) * local(bone)`（列向量约定）；
 * - 蒙皮矩阵 `skin(bone) = world(bone) * inverse(restWorld(bone))`，顶点按四骨加权求和。
 *
 * @note 纯 CPU 逻辑（只依赖 QtGui 的矩阵类型），不需要渲染设备即可单测。
 */
#pragma once

#include <QList>
#include <QPointF>
#include <QtGlobal>

#include <QMatrix4x4>

#include "wallpaper/format/MdlFile.hpp"
#include "wallpaper/format/SceneDocument.hpp"

namespace my_dock::wallpaper::scene
{
/**
 * @brief 一根骨骼相对父级的姿势。
 */
struct PuppetPose
{
    QPointF position;         ///< 相对父级的平移（像素）
    qreal angle{0.0};         ///< 绕视线轴的旋转（弧度）
    QPointF scale{1.0, 1.0};  ///< 相对父级的缩放
};

/**
 * @brief 从一个 4×4 绑定矩阵取出局部姿势。
 * @param matrix 绑定矩阵（列向量约定：平移在最后一列）。
 * @return 姿势；退化矩阵按单位姿势处理。
 */
PuppetPose puppetPoseFromMatrix(const QMatrix4x4& matrix);

/**
 * @brief 把局部姿势转成 4×4 变换（列向量约定：先缩放、再旋转、最后平移）。
 * @param pose 姿势。
 * @return 变换矩阵。
 */
QMatrix4x4 puppetPoseMatrix(const PuppetPose& pose);

/**
 * @brief 两条姿势之间线性插值。
 * @param from 起始姿势。
 * @param to 结束姿势。
 * @param along 0..1 之间的插值系数。
 * @return 插值结果。
 */
PuppetPose blendPuppetPose(const PuppetPose& from, const PuppetPose& to, qreal along);

/**
 * @brief 把一条动画在指定时刻的姿势叠加到现有姿势上（`additive` 层）。
 * @param own 下层已有的姿势。
 * @param frame 动画在该时刻的姿势。
 * @param rest 该骨骼的 rest 姿势。
 * @param along 混合权重 0..1。
 * @return 叠加结果。
 * @note 平移与角度按「相对 rest 的变化量」叠加；缩放按倍率叠加。
 */
PuppetPose addPuppetPose(const PuppetPose& own, const PuppetPose& frame, const PuppetPose& rest,
                         qreal along);

/**
 * @brief 一条动画在指定时刻的每骨姿势。
 * @param animation 动画（含每骨关键帧轨道）。
 * @param timeMs 场景时间（毫秒）。
 * @param rate 播放速度倍率（负数按 0 处理）。
 * @return 每根骨骼的姿势，顺序与 `animation.tracks` 一致；轨道为空时返回空列表。
 * @note 帧号按 `时间 * fps * rate / 1000` 计算，`loop` 取模、`mirror` 往返、`single` 停在末帧。
 */
QList<PuppetPose> puppetAnimationPoses(const format::MdlAnimation& animation, qreal timeMs,
                                       qreal rate);

/**
 * @brief rest 姿势下各骨的世界矩阵（与场景时间无关，可按模型缓存后复用）。
 * @param model 模型（骨骼树与 rest 矩阵）。
 * @return 每根骨骼的世界矩阵；模型没有骨骼时返回空列表。
 */
QList<QMatrix4x4> puppetRestWorldMatrices(const format::MdlFile& model);

/**
 * @brief rest 姿势下各骨世界矩阵的逆（蒙皮用，与场景时间无关，可按模型缓存后复用）。
 * @param model 模型（骨骼树与 rest 矩阵）。
 * @return 每根骨骼的逆矩阵；退化矩阵按单位阵处理，模型没有骨骼时返回空列表。
 */
QList<QMatrix4x4> puppetRestInverseWorldMatrices(const format::MdlFile& model);

/**
 * @brief 按动画层叠加出各骨的世界矩阵。
 * @param model 模型（骨骼树与 rest 矩阵）。
 * @param layers 动画层（按文档顺序）。
 * @param timeMs 场景时间（毫秒）。
 * @note 没有可用动画层的骨骼保持 rest 姿势。
 */
QList<QMatrix4x4> puppetWorldMatrices(const format::MdlFile& model,
                                      const QList<format::SceneAnimationLayer>& layers,
                                      qreal timeMs);

/**
 * @brief 计算蒙皮矩阵（把 rest 姿势下的顶点变换到当前姿势）。
 * @param model 模型（骨骼树与 rest 矩阵）。
 * @param layers 动画层。
 * @param timeMs 场景时间（毫秒）。
 * @param restInverse rest 世界矩阵的逆（`puppetRestInverseWorldMatrices()` 的结果，可按模型缓存）。
 * @return 每根骨骼的蒙皮矩阵；模型没有骨骼、或 `restInverse` 的元素个数与骨骼数不一致时返回
 *         空列表。
 * @note `restInverse` 必须来自同一个模型：元素个数不一致按编程错误断言。
 */
QList<QMatrix4x4> puppetSkinMatrices(const format::MdlFile& model,
                                     const QList<format::SceneAnimationLayer>& layers, qreal timeMs,
                                     const QList<QMatrix4x4>& restInverse);

/**
 * @brief 动画层是否会产生可见变化（用于判断场景是否需要逐帧重绘）。
 * @param model 模型。
 * @param layers 动画层。
 * @return 至少有一层「可见、速率与权重都不为 0、且引用了模型中存在的动画」时返回 true。
 */
bool puppetLayersAnimate(const format::MdlFile& model,
                         const QList<format::SceneAnimationLayer>& layers);
}  // namespace my_dock::wallpaper::scene