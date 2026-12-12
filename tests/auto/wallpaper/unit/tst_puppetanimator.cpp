/**
 * @file   tst_puppetanimator.cpp
 * @brief  PuppetAnimator 单测：绑定矩阵取姿势、关键帧插值与播放模式、父子级联与蒙皮矩阵。
 *
 * @details
 * 全部是纯 CPU 逻辑：用合成骨骼 / 动画验证换算口径，不创建渲染设备。
 */
#include <QElapsedTimer>
#include <QObject>
#include <QTest>
#include <cmath>
#include <optional>

#include <QMatrix4x4>

#include "wallpaper/format/MdlFile.hpp"
#include "wallpaper/scene/PuppetAnimator.hpp"

using my_dock::wallpaper::format::MdlAnimation;
using my_dock::wallpaper::format::MdlAnimationMode;
using my_dock::wallpaper::format::MdlBone;
using my_dock::wallpaper::format::MdlFile;
using my_dock::wallpaper::format::MdlKeyframe;
using my_dock::wallpaper::format::SceneAnimationLayer;
using my_dock::wallpaper::scene::addPuppetPose;
using my_dock::wallpaper::scene::blendPuppetPose;
using my_dock::wallpaper::scene::puppetAnimationPoses;
using my_dock::wallpaper::scene::puppetLayersAnimate;
using my_dock::wallpaper::scene::PuppetPose;
using my_dock::wallpaper::scene::puppetPoseFromMatrix;
using my_dock::wallpaper::scene::puppetPoseMatrix;
using my_dock::wallpaper::scene::puppetRestInverseWorldMatrices;
using my_dock::wallpaper::scene::puppetRestWorldMatrices;
using my_dock::wallpaper::scene::puppetSkinMatrices;
using my_dock::wallpaper::scene::puppetWorldMatrices;

namespace
{
/// 浮点比较容差。
constexpr qreal kEpsilon = 1e-4;

/**
 * @brief 造一根骨骼（rest = 平移 + 旋转 + 缩放）。
 */
MdlBone boneOf(qint32 parent, qreal x, qreal y, qreal angle = 0.0, qreal scale = 1.0)
{
    MdlBone bone;
    bone.parent = parent;
    bone.rest = puppetPoseMatrix(PuppetPose{QPointF(x, y), angle, QPointF(scale, scale)});
    return bone;
}

/**
 * @brief 造一个关键帧。
 */
MdlKeyframe keyOf(qreal x, qreal y, qreal angle = 0.0, qreal scale = 1.0)
{
    MdlKeyframe frame;
    frame.position = QPointF(x, y);
    frame.angle = angle;
    frame.scale = QPointF(scale, scale);
    return frame;
}

/**
 * @brief 造一条动画：每根骨骼一条轨道，关键帧数量由 `frames` 决定。
 */
MdlAnimation animationOf(qint32 id, qreal fps, qint32 frames, MdlAnimationMode mode,
                         const QList<QList<MdlKeyframe>>& tracks)
{
    MdlAnimation animation;
    animation.id = id;
    animation.fps = fps;
    animation.frames = frames;
    animation.mode = mode;
    animation.tracks = tracks;
    return animation;
}

/**
 * @brief 一个两骨模型：根骨骼在原点，子骨骼在 x=10。
 */
MdlFile twoBoneModel()
{
    MdlFile model;
    model.bones.append(boneOf(-1, 0.0, 0.0));
    model.bones.append(boneOf(0, 10.0, 0.0));
    return model;
}

/**
 * @brief 判断两个矩阵是否在容差内相等。
 */
bool nearMatrix(const QMatrix4x4& actual, const QMatrix4x4& expected)
{
    for (qint32 row = 0; row < 4; ++row)
    {
        for (qint32 column = 0; column < 4; ++column)
        {
            if (!(std::abs(static_cast<qreal>(actual(row, column)) -
                           static_cast<qreal>(expected(row, column))) <= kEpsilon))
            {
                return false;
            }
        }
    }
    return true;
}
}  // namespace

/**
 * @brief PuppetAnimator 单测。
 */
class PuppetAnimatorTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 绑定矩阵与姿势互转：平移、旋转、缩放都还原。
    void poseFromMatrix_readsLocalTransform();

    /// @brief 关键帧插值：帧号按 fps 与 rate 计算，loop / mirror / single 取帧正确。
    void animationPoses_selectsFrame_data();
    void animationPoses_selectsFrame();

    /// @brief 叠加与混合：additive 取相对 rest 的变化，普通层按权重线性插值。
    void poseCombine_mixesAndAdds();

    /// @brief 父子级联：子骨骼的世界矩阵在父骨骼之后；无动画时等于 rest。
    void worldMatrices_cascadeParents();

    /// @brief 蒙皮矩阵：rest 时是单位阵，动画平移后变成对应位移。
    void skinMatrices_followAnimation();

    /// @brief 只有引用了存在动画的可见层才算会动。
    void layersAnimate_requiresKnownAnimation();

    /// @brief 多层叠加：非 additive 层按 blend 覆盖下层，additive 层把变化叠加上去。
    void layers_overrideAndAdd();

    /// @brief rate 按倍率缩放时间：0.5 倍速在同样时刻只走到一半。
    void animationPoses_rateScalesTime();

    /// @brief rate 或 blend 为 0 的层不算「会动」。
    void layersAnimate_ignoresZeroRateOrBlend();

    /// @brief CPU 侧的骨骼矩阵求值成本：64 骨模型每帧耗时应远小于一帧预算。
    void skinMatrices_staysCheapFor64Bones();
};

void PuppetAnimatorTest::poseFromMatrix_readsLocalTransform()
{
    const PuppetPose pose = puppetPoseFromMatrix(
        puppetPoseMatrix(PuppetPose{QPointF(12.0, -7.0), 0.5, QPointF(2.0, 3.0)}));
    QVERIFY(std::abs(pose.position.x() - 12.0) <= kEpsilon);
    QVERIFY(std::abs(pose.position.y() + 7.0) <= kEpsilon);
    QVERIFY(std::abs(pose.angle - 0.5) <= kEpsilon);
    QVERIFY(std::abs(pose.scale.x() - 2.0) <= kEpsilon);
    QVERIFY(std::abs(pose.scale.y() - 3.0) <= kEpsilon);
}

void PuppetAnimatorTest::animationPoses_selectsFrame_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<int>("timeMs");
    QTest::addColumn<double>("expectedX");
    // 动画：2 帧、10 fps（每帧 100 ms），关键帧 x = 0, 10, 20（末键回绕）
    QTest::newRow("loop@0") << static_cast<int>(MdlAnimationMode::Loop) << 0 << 0.0;
    QTest::newRow("loop@150") << static_cast<int>(MdlAnimationMode::Loop) << 150 << 15.0;
    QTest::newRow("loop@350") << static_cast<int>(MdlAnimationMode::Loop) << 350 << 15.0;
    QTest::newRow("mirror@350") << static_cast<int>(MdlAnimationMode::Mirror) << 350 << 5.0;
    QTest::newRow("single@350") << static_cast<int>(MdlAnimationMode::Single) << 350 << 20.0;
    QTest::newRow("negative") << static_cast<int>(MdlAnimationMode::Loop) << -100 << 0.0;
}

void PuppetAnimatorTest::animationPoses_selectsFrame()
{
    QFETCH(int, mode);
    QFETCH(int, timeMs);
    QFETCH(double, expectedX);
    const MdlAnimation animation =
        animationOf(7, 10.0, 2, static_cast<MdlAnimationMode>(mode),
                    {QList<MdlKeyframe>{keyOf(0.0, 0.0), keyOf(10.0, 0.0), keyOf(20.0, 0.0)}});
    const QList<PuppetPose> poses =
        puppetAnimationPoses(animation, static_cast<qreal>(timeMs), 1.0);
    QCOMPARE(poses.size(), qsizetype{1});
    QVERIFY2(
        std::abs(poses.at(0).position.x() - expectedX) <= kEpsilon,
        qPrintable(QStringLiteral("x=%1，期望 %2").arg(poses.at(0).position.x()).arg(expectedX)));
}

void PuppetAnimatorTest::poseCombine_mixesAndAdds()
{
    const PuppetPose from{QPointF(0.0, 0.0), 0.0, QPointF(1.0, 1.0)};
    const PuppetPose to{QPointF(10.0, 4.0), 0.4, QPointF(2.0, 3.0)};
    const PuppetPose mixed = blendPuppetPose(from, to, 0.5);
    QVERIFY(std::abs(mixed.position.x() - 5.0) <= kEpsilon);
    QVERIFY(std::abs(mixed.angle - 0.2) <= kEpsilon);
    QVERIFY(std::abs(mixed.scale.y() - 2.0) <= kEpsilon);

    // additive：把「帧相对 rest 的变化」按权重加到下层姿势上
    const PuppetPose own{QPointF(1.0, 1.0), 0.1, QPointF(1.0, 1.0)};
    const PuppetPose rest{QPointF(0.0, 0.0), 0.0, QPointF(1.0, 1.0)};
    const PuppetPose added = addPuppetPose(own, to, rest, 0.5);
    QVERIFY(std::abs(added.position.x() - 6.0) <= kEpsilon);
    QVERIFY(std::abs(added.angle - 0.3) <= kEpsilon);
    QVERIFY(std::abs(added.scale.x() - 1.5) <= kEpsilon);
}

void PuppetAnimatorTest::worldMatrices_cascadeParents()
{
    const MdlFile model = twoBoneModel();
    const QList<QMatrix4x4> rest = puppetRestWorldMatrices(model);
    QCOMPARE(rest.size(), qsizetype{2});
    QVERIFY(nearMatrix(rest.at(0), QMatrix4x4()));
    // 子骨骼 rest 相对父级平移 10，父级在原点
    QVERIFY(std::abs(static_cast<qreal>(rest.at(1)(0, 3)) - 10.0) <= kEpsilon);

    // 根骨骼动画把整体平移到 x=100：子骨骼跟着走
    MdlFile animated = model;
    animated.animations.append(
        animationOf(1, 10.0, 2, MdlAnimationMode::Loop,
                    {QList<MdlKeyframe>{keyOf(100.0, 0.0), keyOf(100.0, 0.0), keyOf(100.0, 0.0)},
                     QList<MdlKeyframe>{keyOf(10.0, 0.0), keyOf(10.0, 0.0), keyOf(10.0, 0.0)}}));
    SceneAnimationLayer layer;
    layer.animation = 1;
    const QList<QMatrix4x4> worlds = puppetWorldMatrices(animated, {layer}, 0.0);
    QVERIFY(std::abs(static_cast<qreal>(worlds.at(1)(0, 3)) - 110.0) <= kEpsilon);
}

void PuppetAnimatorTest::skinMatrices_followAnimation()
{
    MdlFile model = twoBoneModel();
    const QList<QMatrix4x4> restInverse = puppetRestInverseWorldMatrices(model);
    const QList<QMatrix4x4> restSkins = puppetSkinMatrices(model, {}, 0.0, restInverse);
    QCOMPARE(restSkins.size(), qsizetype{2});
    QVERIFY(nearMatrix(restSkins.at(0), QMatrix4x4()));
    QVERIFY(nearMatrix(restSkins.at(1), QMatrix4x4()));

    model.animations.append(
        animationOf(3, 10.0, 2, MdlAnimationMode::Loop,
                    {QList<MdlKeyframe>{keyOf(10.0, 0.0), keyOf(10.0, 0.0), keyOf(10.0, 0.0)},
                     QList<MdlKeyframe>{keyOf(30.0, 0.0), keyOf(30.0, 0.0), keyOf(30.0, 0.0)}}));
    SceneAnimationLayer layer;
    layer.animation = 3;
    const QList<QMatrix4x4> skins = puppetSkinMatrices(model, {layer}, 0.0, restInverse);
    // 根骨骼平移 10：蒙皮矩阵把顶点整体右移 10
    QVERIFY(std::abs(static_cast<qreal>(skins.at(0)(0, 3)) - 10.0) <= kEpsilon);
    // 子骨骼轨道把局部位置从 10 变到 30（父级已经右移 10）：世界矩阵是 40，绑定时是 10，
    // 蒙皮矩阵的平移是 30
    QVERIFY(std::abs(static_cast<qreal>(skins.at(1)(0, 3)) - 30.0) <= kEpsilon);
}

void PuppetAnimatorTest::layersAnimate_requiresKnownAnimation()
{
    MdlFile model = twoBoneModel();
    model.animations.append(
        animationOf(5, 10.0, 2, MdlAnimationMode::Loop,
                    {QList<MdlKeyframe>{keyOf(0.0, 0.0)}, QList<MdlKeyframe>{keyOf(0.0, 0.0)}}));
    SceneAnimationLayer layer;
    layer.animation = 5;
    QVERIFY(puppetLayersAnimate(model, {layer}));
    layer.visible = false;
    QVERIFY(!puppetLayersAnimate(model, {layer}));
    layer.visible = true;
    layer.animation = 99;
    QVERIFY(!puppetLayersAnimate(model, {layer}));
    QVERIFY(!puppetLayersAnimate(model, {}));
}

void PuppetAnimatorTest::layers_overrideAndAdd()
{
    // 单骨模型：rest 在 x=0；动画 A 把局部位置移到 10，动画 B 移到 10 且相对 rest 的变化是 10
    MdlFile model = twoBoneModel();
    model.animations.append(
        animationOf(1, 10.0, 2, MdlAnimationMode::Loop,
                    {QList<MdlKeyframe>{keyOf(10.0, 0.0), keyOf(10.0, 0.0), keyOf(10.0, 0.0)},
                     QList<MdlKeyframe>{keyOf(0.0, 0.0), keyOf(0.0, 0.0), keyOf(0.0, 0.0)}}));
    model.animations.append(
        animationOf(2, 10.0, 2, MdlAnimationMode::Loop,
                    {QList<MdlKeyframe>{keyOf(10.0, 0.0), keyOf(10.0, 0.0), keyOf(10.0, 0.0)},
                     QList<MdlKeyframe>{keyOf(10.0, 0.0), keyOf(10.0, 0.0), keyOf(10.0, 0.0)}}));

    // 只有 A（blend 1）：根骨骼局部位置 10
    SceneAnimationLayer layerA;
    layerA.animation = 1;
    QList<QMatrix4x4> worlds = puppetWorldMatrices(model, {layerA}, 0.0);
    QVERIFY(std::abs(static_cast<qreal>(worlds.at(0)(0, 3)) - 10.0) <= kEpsilon);

    // B 以 blend 0.5 覆盖 A：姿势从 10 插值到关键帧 10，仍是 10（两段动画的目标一致）
    SceneAnimationLayer layerB;
    layerB.animation = 2;
    layerB.blend = 0.5;
    worlds = puppetWorldMatrices(model, {layerA, layerB}, 0.0);
    QVERIFY(std::abs(static_cast<qreal>(worlds.at(0)(0, 3)) - 10.0) <= kEpsilon);

    // 把 A 的位移改小到 4：A=4，B 以 blend 0.5 覆盖到 10 → 7
    model.animations[0].tracks[0] = {keyOf(4.0, 0.0), keyOf(4.0, 0.0), keyOf(4.0, 0.0)};
    worlds = puppetWorldMatrices(model, {layerA, layerB}, 0.0);
    QVERIFY(std::abs(static_cast<qreal>(worlds.at(0)(0, 3)) - 7.0) <= kEpsilon);

    // B 改为 additive、blend 0.5：在 A=4 之上叠加「相对 rest 的变化 10」的一半 → 9
    layerB.additive = true;
    worlds = puppetWorldMatrices(model, {layerA, layerB}, 0.0);
    QVERIFY(std::abs(static_cast<qreal>(worlds.at(0)(0, 3)) - 9.0) <= kEpsilon);
}

void PuppetAnimatorTest::animationPoses_rateScalesTime()
{
    const MdlAnimation animation =
        animationOf(1, 10.0, 4, MdlAnimationMode::Loop,
                    {QList<MdlKeyframe>{keyOf(0.0, 0.0), keyOf(10.0, 0.0), keyOf(20.0, 0.0),
                                        keyOf(30.0, 0.0), keyOf(40.0, 0.0)}});
    // 100ms 走 1 帧：1 倍速到 x=10，0.5 倍速到 x=5
    QVERIFY(std::abs(puppetAnimationPoses(animation, 100.0, 1.0).at(0).position.x() - 10.0) <=
            kEpsilon);
    QVERIFY(std::abs(puppetAnimationPoses(animation, 100.0, 0.5).at(0).position.x() - 5.0) <=
            kEpsilon);
    // rate 0 停在首帧
    QVERIFY(std::abs(puppetAnimationPoses(animation, 500.0, 0.0).at(0).position.x() - 0.0) <=
            kEpsilon);
}

void PuppetAnimatorTest::layersAnimate_ignoresZeroRateOrBlend()
{
    MdlFile model = twoBoneModel();
    model.animations.append(
        animationOf(5, 10.0, 2, MdlAnimationMode::Loop,
                    {QList<MdlKeyframe>{keyOf(0.0, 0.0)}, QList<MdlKeyframe>{keyOf(0.0, 0.0)}}));
    SceneAnimationLayer layer;
    layer.animation = 5;
    QVERIFY(puppetLayersAnimate(model, {layer}));
    layer.rate = 0.0;
    QVERIFY(!puppetLayersAnimate(model, {layer}));
    layer.rate = 1.0;
    layer.blend = 0.0;
    QVERIFY(!puppetLayersAnimate(model, {layer}));
}

void PuppetAnimatorTest::skinMatrices_staysCheapFor64Bones()
{
    // 64 根骨骼的链：每骨一条两键轨道，覆盖解析器允许的最大规模（着色器容量也是 64）
    MdlFile model;
    for (qint32 bone = 0; bone < 64; ++bone)
    {
        model.bones.append(boneOf(bone - 1, bone == 0 ? 0.0 : 1.0, 0.0));
    }
    QList<QList<MdlKeyframe>> tracks;
    for (qint32 bone = 0; bone < 64; ++bone)
    {
        tracks.append({keyOf(static_cast<qreal>(bone % 3), 0.0, 0.01 * bone),
                       keyOf(static_cast<qreal>(bone % 3) + 1.0, 0.0, 0.01 * bone + 0.1),
                       keyOf(static_cast<qreal>(bone % 3), 0.0, 0.01 * bone)});
    }
    model.animations.append(animationOf(1, 30.0, 2, MdlAnimationMode::Loop, tracks));
    SceneAnimationLayer layer;
    layer.animation = 1;
    const QList<QMatrix4x4> restInverse = puppetRestInverseWorldMatrices(model);

    constexpr qint32 kIterations = 1000;
    QElapsedTimer timer;
    timer.start();
    qint64 sink = 0;
    for (qint32 iteration = 0; iteration < kIterations; ++iteration)
    {
        const QList<QMatrix4x4> skins =
            puppetSkinMatrices(model, {layer}, static_cast<qreal>(iteration), restInverse);
        sink += skins.size();
    }
    const qreal perCallMs = static_cast<qreal>(timer.nsecsElapsed()) / 1000.0 / kIterations;
    qInfo().noquote()
        << QStringLiteral("64 骨蒙皮矩阵求值：平均 %1 µs/次").arg(perCallMs, 0, 'f', 2);
    QCOMPARE(sink, static_cast<qint64>(kIterations) * 64);
    // 宽松上界：64 骨一次求值应在 1 ms 内（实测远小于它），超了说明算法退化了
    QVERIFY2(perCallMs < 1000.0, qPrintable(QStringLiteral("每次求值 %1 µs").arg(perCallMs)));
}

QTEST_GUILESS_MAIN(PuppetAnimatorTest)

#include "tst_puppetanimator.moc"
