/**
 * @file   PuppetAnimator.cpp
 * @brief  puppet 骨骼动画求值实现（口径见头文件）。
 */
#include <cmath>

#include "wallpaper/scene/PuppetAnimator.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
/// 圆周率：Qt 的 rotate 用角度制，这里做弧度换算。
constexpr qreal kPi = 3.14159265358979323846;

/**
 * @brief 把角度差折到 (-π, π]。
 * @param delta 角度差（弧度）。
 * @return 最短弧上的等价角度。
 * @note rest 角度来自 atan2（(-π, π]），关键帧角度是文件原值，两者相减可能差整圈。
 */
qreal shortestAngle(qreal delta)
{
    while (delta > kPi)
    {
        delta -= 2.0 * kPi;
    }
    while (delta <= -kPi)
    {
        delta += 2.0 * kPi;
    }
    return delta;
}

/**
 * @brief 取矩阵某元素（行列均为 0 基）。
 * @param matrix 矩阵。
 * @param row 行。
 * @param column 列。
 * @return 元素值。
 */
qreal element(const QMatrix4x4& matrix, qint32 row, qint32 column)
{
    return static_cast<qreal>(matrix(row, column));
}

/**
 * @brief 按模型里的 id 找动画（只读）。
 * @param model 模型。
 * @param id 动画 id。
 * @return 动画指针；找不到返回 nullptr。
 */
const format::MdlAnimation* findAnimation(const format::MdlFile& model, qint32 id)
{
    for (const format::MdlAnimation& animation : model.animations)
    {
        if (animation.id == id)
        {
            return &animation;
        }
    }
    return nullptr;
}
}  // namespace

PuppetPose puppetPoseFromMatrix(const QMatrix4x4& matrix)
{
    PuppetPose pose;
    const qreal a = element(matrix, 0, 0);
    const qreal b = element(matrix, 1, 0);
    const qreal c = element(matrix, 0, 1);
    const qreal d = element(matrix, 1, 1);
    const qreal across = std::hypot(a, b);
    const qreal down = std::hypot(c, d);
    const bool flipped = a * d - b * c < 0.0;
    pose.position = QPointF(element(matrix, 0, 3), element(matrix, 1, 3));
    pose.angle = std::atan2(b, a);
    pose.scale = QPointF(across, flipped ? -down : down);
    if (!std::isfinite(pose.position.x()) || !std::isfinite(pose.position.y()) ||
        !std::isfinite(pose.angle) || !std::isfinite(pose.scale.x()) ||
        !std::isfinite(pose.scale.y()))
    {
        return PuppetPose{};
    }
    return pose;
}

QMatrix4x4 puppetPoseMatrix(const PuppetPose& pose)
{
    QMatrix4x4 matrix;
    matrix.translate(static_cast<float>(pose.position.x()), static_cast<float>(pose.position.y()),
                     0.0F);
    matrix.rotate(static_cast<float>(pose.angle * 180.0 / kPi), 0.0F, 0.0F, 1.0F);
    matrix.scale(static_cast<float>(pose.scale.x()), static_cast<float>(pose.scale.y()), 1.0F);
    return matrix;
}

PuppetPose blendPuppetPose(const PuppetPose& from, const PuppetPose& to, qreal along)
{
    const auto lerp = [along](qreal a, qreal b) -> qreal
    {
        return a + (b - a) * along;
    };
    PuppetPose pose;
    pose.position =
        QPointF(lerp(from.position.x(), to.position.x()), lerp(from.position.y(), to.position.y()));
    // 角度按最短弧插值：rest 与关键帧可能差整圈，直接线性插值会让骨骼整圈旋转
    pose.angle = from.angle + shortestAngle(to.angle - from.angle) * along;
    pose.scale = QPointF(lerp(from.scale.x(), to.scale.x()), lerp(from.scale.y(), to.scale.y()));
    return pose;
}

PuppetPose addPuppetPose(const PuppetPose& own, const PuppetPose& frame, const PuppetPose& rest,
                         qreal along)
{
    const auto offset = [along](qreal ownValue, qreal frameValue, qreal restValue) -> qreal
    {
        return ownValue + (frameValue - restValue) * along;
    };
    const auto factor = [along](qreal ownValue, qreal frameValue, qreal restValue) -> qreal
    {
        const qreal ratio = qAbs(restValue) > 1e-6 ? frameValue / restValue : 1.0;
        return ownValue * (1.0 + (ratio - 1.0) * along);
    };
    PuppetPose pose;
    pose.position = QPointF(offset(own.position.x(), frame.position.x(), rest.position.x()),
                            offset(own.position.y(), frame.position.y(), rest.position.y()));
    pose.angle = own.angle + shortestAngle(frame.angle - rest.angle) * along;
    pose.scale = QPointF(factor(own.scale.x(), frame.scale.x(), rest.scale.x()),
                         factor(own.scale.y(), frame.scale.y(), rest.scale.y()));
    return pose;
}

QList<PuppetPose> puppetAnimationPoses(const format::MdlAnimation& animation, qreal timeMs,
                                       qreal rate)
{
    QList<PuppetPose> poses;
    if (animation.tracks.isEmpty() || !(animation.fps > 0.0) || animation.frames <= 0)
    {
        return poses;
    }
    const qreal length = static_cast<qreal>(animation.frames);
    qreal frame = qMax(0.0, timeMs) * animation.fps * qMax(0.0, rate) / 1000.0;
    switch (animation.mode)
    {
        case format::MdlAnimationMode::Loop:
            frame = std::fmod(frame, length);
            break;
        case format::MdlAnimationMode::Mirror:
        {
            const qreal turn = std::fmod(frame, length * 2.0);
            frame = turn > length ? length * 2.0 - turn : turn;
            break;
        }
        case format::MdlAnimationMode::Single:
            // 停在第 `frames` 帧：按 WE 的约定末键与首键相同（末键是回绕键），一次性动画
            // 播完回到起始姿势
            frame = qMin(frame, length);
            break;
    }
    const qsizetype first = static_cast<qsizetype>(std::floor(frame));
    const qreal along = frame - static_cast<qreal>(first);
    poses.reserve(animation.tracks.size());
    for (const QList<format::MdlKeyframe>& track : animation.tracks)
    {
        if (track.isEmpty())
        {
            poses.append(PuppetPose{});
            continue;
        }
        const qsizetype last = track.size() - 1;
        const qsizetype now = qMin(first, last);
        const qsizetype next = qMin(now + 1, last);
        const format::MdlKeyframe& a = track.at(now);
        const format::MdlKeyframe& b = track.at(next);
        const PuppetPose from{a.position, a.angle, a.scale};
        const PuppetPose to{b.position, b.angle, b.scale};
        poses.append(blendPuppetPose(from, to, along));
    }
    return poses;
}

QList<QMatrix4x4> puppetWorldMatrices(const format::MdlFile& model,
                                      const QList<format::SceneAnimationLayer>& layers,
                                      qreal timeMs)
{
    QList<QMatrix4x4> worlds;
    if (model.bones.isEmpty())
    {
        return worlds;
    }
    // 先取 rest 局部姿势，再按文档顺序叠加动画层
    QList<PuppetPose> poses;
    poses.reserve(model.bones.size());
    for (const format::MdlBone& bone : model.bones)
    {
        poses.append(puppetPoseFromMatrix(bone.rest));
    }
    QList<PuppetPose> rest = poses;
    for (const format::SceneAnimationLayer& layer : layers)
    {
        if (!layer.visible)
        {
            continue;
        }
        const format::MdlAnimation* animation = findAnimation(model, layer.animation);
        if (animation == nullptr)
        {
            continue;
        }
        const QList<PuppetPose> frames = puppetAnimationPoses(*animation, timeMs, layer.rate);
        const qreal blend = qBound(0.0, layer.blend, 1.0);
        for (qsizetype bone = 0; bone < poses.size() && bone < frames.size(); ++bone)
        {
            poses[bone] = layer.additive
                              ? addPuppetPose(poses.at(bone), frames.at(bone), rest.at(bone), blend)
                              : blendPuppetPose(poses.at(bone), frames.at(bone), blend);
        }
    }
    // 自根往叶级联：world = world(parent) * local
    worlds.reserve(model.bones.size());
    for (qsizetype bone = 0; bone < model.bones.size(); ++bone)
    {
        const QMatrix4x4 local = puppetPoseMatrix(poses.at(bone));
        const qint32 parent = model.bones.at(bone).parent;
        worlds.append(parent >= 0 && parent < bone ? worlds.at(parent) * local : local);
    }
    return worlds;
}

QList<QMatrix4x4> puppetRestWorldMatrices(const format::MdlFile& model)
{
    return puppetWorldMatrices(model, {}, 0.0);
}

QList<QMatrix4x4> puppetRestInverseWorldMatrices(const format::MdlFile& model)
{
    const QList<QMatrix4x4> rest = puppetRestWorldMatrices(model);
    QList<QMatrix4x4> inverses;
    inverses.reserve(rest.size());
    for (const QMatrix4x4& matrix : rest)
    {
        bool invertible = false;
        const QMatrix4x4 inverse = matrix.inverted(&invertible);
        inverses.append(invertible ? inverse : QMatrix4x4());
    }
    return inverses;
}

QList<QMatrix4x4> puppetSkinMatrices(const format::MdlFile& model,
                                     const QList<format::SceneAnimationLayer>& layers, qreal timeMs,
                                     const QList<QMatrix4x4>& restInverse)
{
    if (model.bones.isEmpty())
    {
        return {};
    }
    const QList<QMatrix4x4> posed = puppetWorldMatrices(model, layers, timeMs);
    // rest 世界矩阵的逆与场景时间无关：调用方按模型缓存后传进来，每帧只做「当前姿势 × 逆」
    Q_ASSERT(restInverse.size() == posed.size());
    if (restInverse.size() != posed.size())
    {
        return {};
    }
    QList<QMatrix4x4> skins;
    skins.reserve(posed.size());
    for (qsizetype bone = 0; bone < posed.size(); ++bone)
    {
        skins.append(posed.at(bone) * restInverse.at(bone));
    }
    return skins;
}

bool puppetLayersAnimate(const format::MdlFile& model,
                         const QList<format::SceneAnimationLayer>& layers)
{
    // 只有「引用了存在的动画、可见、速率与权重都不为 0」的层才会真的改变姿势：
    // `rate <= 0` 时每帧都是第 0 帧，`blend == 0` 时姿势不被覆盖
    for (const format::SceneAnimationLayer& layer : layers)
    {
        if (!layer.visible || !(layer.rate > 0.0) || !(layer.blend > 0.0))
        {
            continue;
        }
        if (findAnimation(model, layer.animation) != nullptr)
        {
            return true;
        }
    }
    return false;
}
}  // namespace my_dock::wallpaper::scene