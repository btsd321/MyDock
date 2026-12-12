/**
 * @file   tst_particlesystem.cpp
 * @brief  ParticleSystem 单测：生成、上限、寿命回收、确定性、透明度与降级记录。
 *
 * @details
 * 用例直接构造粒子 preset 的 JSON 文本（字段与本机壁纸 `leaves5` 同构），走真实解析路径，
 * 再用固定种子验证模拟结果可复现。
 */
#include <QList>
#include <QObject>
#include <QString>
#include <QTest>
#include <cmath>
#include <limits>
#include <optional>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/format/ParticleDocument.hpp"
#include "wallpaper/scene/ParticleSystem.hpp"
#include "wallpaper/scene/detail/SceneRendererTypes.hpp"

using my_dock::wallpaper::format::parseParticlePreset;
using my_dock::wallpaper::format::ParticleInstanceOverride;
using my_dock::wallpaper::format::ParticlePreset;
using my_dock::wallpaper::scene::particleSpriteFrame;
using my_dock::wallpaper::scene::ParticleState;
using my_dock::wallpaper::scene::ParticleSystem;

namespace
{
/**
 * @brief 构造一个最小可用 preset 的 JSON。
 * @param maxCount 粒子数上限。
 * @param rate 每秒生成数。
 * @param startTime 预热秒数。
 * @param extra 追加在根对象里的字段（含前导逗号）。
 * @return JSON 字节。
 */
QByteArray presetJson(qint32 maxCount, qreal rate, qreal startTime, const QByteArray& extra = {})
{
    return QByteArrayLiteral("{\"material\": \"m\", \"maxcount\": ") +
           QByteArray::number(maxCount) + QByteArrayLiteral(", \"starttime\": ") +
           QByteArray::number(startTime) +
           QByteArrayLiteral(
               ", \"emitter\": [{\"name\": \"sphererandom\", \"origin\": "
               "\"0 0 0\", \"rate\": ") +
           QByteArray::number(rate) +
           QByteArrayLiteral(
               "}], \"initializer\": [{\"name\": \"lifetimerandom\", \"min\": 4, "
               "\"max\": 4}, {\"name\": \"velocityrandom\", \"min\": \"0 -100 0\", "
               "\"max\": \"0 -100 0\"}], \"operator\": "
               "[{\"name\": \"movement\"}]") +
           extra + QByteArrayLiteral("}");
}

/**
 * @brief 按固定步长推进模拟。
 * @param system 模拟器。
 * @param seconds 总时长。
 */
void step(ParticleSystem& system, qreal seconds)
{
    constexpr qreal kStep = 1.0 / 60.0;
    for (qreal elapsed = 0.0; elapsed < seconds; elapsed += kStep)
    {
        system.advance(kStep);
    }
}
}  // namespace

/**
 * @brief 粒子模拟单测。
 */
class ParticleSystemTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 预热后立即有粒子，粒子数量不超过上限。
    void simulate_prewarmSpawnsParticles();

    /// @brief 粒子数封顶、寿命到点回收、位置随时间下落。
    void simulate_capsAndRecycles();

    /// @brief 同种子两次模拟结果完全一致。
    void simulate_deterministic();

    /// @brief 透明度按寿命比例淡入淡出。
    void simulate_alphaFade();

    /// @brief 未实现的发射器 / 算子 / 渲染器记入 unsupported，rate 为 0 不算动画。
    void simulate_reportsUnsupported();

    /// @brief 实例覆盖倍率：count 乘上限，size / lifetime / speed 乘到粒子初值上。
    void simulate_instanceOverride();

    /// @brief 雪碧图帧号按年龄推进，sequencemultiplier 决定循环次数。
    void simulate_spriteFrameFollowsAge();

    /// @brief 一次性推 60 步与分 60 次各推 1 步得到完全相同的粒子（含预热步数）。
    void simulate_advanceSteps_matchesChunkedAdvance();

    /// @brief movement 没写 gravity 时保持匀速（WE 的默认零重力）。
    void simulate_movementWithoutGravity_keepsVelocity();

    /// @brief `rotationrandom` 的三轴各自独立随机，不会被压缩到单一轴。
    void simulate_rotationRandom_isThreeAxis();

    /// @brief `angularvelocityrandom` 的三轴各自独立随机，`exponent` 偏置生效。
    void simulate_angularVelocityRandom_isThreeAxis();

    /// @brief `angularmovement` 施加角加速度并让角速度按 drag 衰减。
    void simulate_angularMovement_appliesForceAndDrag();

    /// @brief 顶点四角按三维旋转收缩：rotX 压高度、rotY 压宽度、rotZ 只转不缩。
    void render_quadShrinksOnTiltedRotation();
};

void ParticleSystemTest::simulate_prewarmSpawnsParticles()
{
    QString error;
    const std::optional<ParticlePreset> preset =
        parseParticlePreset(presetJson(20, 10.0, 3.0), &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem system(*preset, {}, 1);
    QVERIFY(system.animated());
    QVERIFY(!system.particles().isEmpty());
    QVERIFY(system.particles().size() <= 20);
}

void ParticleSystemTest::simulate_capsAndRecycles()
{
    QString error;
    const std::optional<ParticlePreset> preset =
        parseParticlePreset(presetJson(3, 100.0, 0.0), &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem system(*preset, {}, 1);

    step(system, 2.0);
    QCOMPARE(system.particles().size(), qsizetype{3});
    const qreal yBefore = system.particles().at(0).position.y();
    step(system, 1.0);
    QCOMPARE(system.particles().size(), qsizetype{3});
    QVERIFY(system.particles().at(0).position.y() < yBefore);
    for (const ParticleState& particle : system.particles())
    {
        QVERIFY(particle.age < particle.lifetime);
    }
    // 寿命 4 s：推进到 11 s 后仍然有粒子（持续补充），但每个都在寿命内
    step(system, 8.0);
    QVERIFY(!system.particles().isEmpty());
    for (const ParticleState& particle : system.particles())
    {
        QVERIFY(particle.age < particle.lifetime);
    }
}

void ParticleSystemTest::simulate_deterministic()
{
    QString error;
    const std::optional<ParticlePreset> preset =
        parseParticlePreset(presetJson(20, 10.0, 1.0), &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem first(*preset, {}, 42);
    ParticleSystem second(*preset, {}, 42);
    step(first, 2.0);
    step(second, 2.0);
    QCOMPARE(first.particles().size(), second.particles().size());
    for (qsizetype index = 0; index < first.particles().size(); ++index)
    {
        QCOMPARE(first.particles().at(index).position, second.particles().at(index).position);
        QCOMPARE(first.particles().at(index).lifetime, second.particles().at(index).lifetime);
        QCOMPARE(first.particles().at(index).size, second.particles().at(index).size);
    }
}

void ParticleSystemTest::simulate_alphaFade()
{
    const QByteArray json = QByteArrayLiteral(
        "{\"material\": \"m\", \"maxcount\": 1, \"emitter\": [{\"name\": \"sphererandom\", "
        "\"rate\": 1}], \"initializer\": [{\"name\": \"lifetimerandom\", \"min\": 10, \"max\": "
        "10}], \"operator\": [{\"name\": \"alphafade\", \"fadeintime\": 0.2, "
        "\"fadeouttime\": 0.8}]}");
    QString error;
    const std::optional<ParticlePreset> preset = parseParticlePreset(json, &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem system(*preset, {}, 1);

    step(system, 1.0);
    QCOMPARE(system.particles().size(), qsizetype{1});
    const qreal early = system.particles().at(0).alpha;
    step(system, 2.0);
    const qreal middle = system.particles().at(0).alpha;
    // 寿命 10 s、80% 之后开始淡出：推进到 ~9.5 s 时透明度应明显低于中段
    step(system, 7.5);
    QCOMPARE(system.particles().size(), qsizetype{1});
    const qreal late = system.particles().at(0).alpha;
    QVERIFY(middle > early);
    QVERIFY(middle > late);
    QVERIFY(late < 0.5);
}

void ParticleSystemTest::simulate_reportsUnsupported()
{
    const QByteArray json = QByteArrayLiteral(
        "{\"material\": \"m\", \"maxcount\": 4, \"emitter\": [{\"name\": \"boxrandom\", "
        "\"rate\": 0}], \"operator\": [{\"name\": \"turbulence\"}], \"renderer\": [{\"name\": "
        "\"rope\"}]}");
    QString error;
    const std::optional<ParticlePreset> preset = parseParticlePreset(json, &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem system(*preset, {}, 3);
    QVERIFY(!system.animated());
    QVERIFY(system.unsupported().contains(QStringLiteral("boxrandom")));
    QVERIFY(system.unsupported().contains(QStringLiteral("turbulence")));
    QVERIFY(system.unsupported().contains(QStringLiteral("rope")));
    QVERIFY(!system.usesSpriteRenderer());
    QVERIFY(system.particles().isEmpty());
}

void ParticleSystemTest::simulate_instanceOverride()
{
    QString error;
    // preset：上限 10、rate 100/s、寿命固定 4 s、初速度 y = -100，没有 sizerandom（基准尺寸 1
    // 像素）
    const std::optional<ParticlePreset> preset =
        parseParticlePreset(presetJson(10, 100.0, 0.0), &error);
    QVERIFY2(preset.has_value(), qPrintable(error));

    ParticleInstanceOverride instance;
    instance.count = 2.0;
    instance.lifetime = 2.0;
    instance.size = 5.0;
    instance.speed = 0.5;
    ParticleSystem system(*preset, instance, 7);

    // count 乘最大粒子数：10 -> 20
    QCOMPARE(system.maxCount(), qint32{20});
    // 只推进一个子步：新粒子在子步末尾生成，还没被 `movement` 的重力改过速度
    system.advance(1.0 / 60.0);
    QVERIFY(!system.particles().isEmpty());
    const ParticleState& particle = system.particles().constFirst();
    // preset 没有 sizerandom 时用的是结构体默认值 1.0，只乘 instanceoverride.size（不做 /2 换算）
    QCOMPARE(particle.size, 5.0);
    QCOMPARE(particle.lifetime, 8.0);
    QCOMPARE(particle.velocity.y(), -50.0F);
}

void ParticleSystemTest::simulate_spriteFrameFollowsAge()
{
    // 5 帧、倍率 1：寿命走到 45% 时是第 2 帧，99% 时是最后一帧
    QCOMPARE(particleSpriteFrame(0.0, 10.0, 5, 1.0), qint32{0});
    QCOMPARE(particleSpriteFrame(4.5, 10.0, 5, 1.0), qint32{2});
    QCOMPARE(particleSpriteFrame(9.9, 10.0, 5, 1.0), qint32{4});
    // 倍率 3：整段动画在寿命里循环 3 次
    QCOMPARE(particleSpriteFrame(1.5, 10.0, 5, 3.0), qint32{2});
    QCOMPARE(particleSpriteFrame(9.9, 10.0, 5, 3.0), qint32{4});
    // 单帧、寿命为 0 都退化为第 0 帧
    QCOMPARE(particleSpriteFrame(1.0, 2.0, 1, 1.0), qint32{0});
    QCOMPARE(particleSpriteFrame(1.0, 0.0, 5, 1.0), qint32{0});
}

void ParticleSystemTest::simulate_advanceSteps_matchesChunkedAdvance()
{
    QString error;
    const std::optional<ParticlePreset> preset =
        parseParticlePreset(presetJson(6, 30.0, 1.0), &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem whole(*preset, {}, 11);
    ParticleSystem chunked(*preset, {}, 11);
    // 两个系统构造时都按 starttime 预热过，步数应当相同
    QCOMPARE(whole.steps(), chunked.steps());
    const qint32 prewarmSteps = whole.steps();
    whole.advanceSteps(60);
    for (qint32 index = 0; index < 60; ++index)
    {
        chunked.advance(1.0 / 60.0);
    }
    QCOMPARE(whole.steps(), prewarmSteps + 60);
    QCOMPARE(chunked.steps(), whole.steps());
    QCOMPARE(whole.particles().size(), chunked.particles().size());
    for (qsizetype index = 0; index < whole.particles().size(); ++index)
    {
        QCOMPARE(whole.particles().at(index).position, chunked.particles().at(index).position);
        QCOMPARE(whole.particles().at(index).age, chunked.particles().at(index).age);
    }
}

void ParticleSystemTest::simulate_movementWithoutGravity_keepsVelocity()
{
    QString error;
    // rate 60/s：单个 1/60 秒的步就会生成一颗粒子
    const std::optional<ParticlePreset> preset =
        parseParticlePreset(presetJson(2, 60.0, 0.0), &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem system(*preset, {}, 5);
    system.advanceSteps(1);
    QCOMPARE(system.particles().size(), qsizetype{1});
    const qreal velocityBefore = system.particles().constFirst().velocity.y();
    system.advanceSteps(60);
    // 零重力：速度不变，位置匀速移动（preset 给的是 y = -100 像素/秒）
    QCOMPARE(system.particles().constFirst().velocity.y(), velocityBefore);
    QCOMPARE(velocityBefore, -100.0);
}

void ParticleSystemTest::simulate_rotationRandom_isThreeAxis()
{
    QString error;
    // 与壁纸 leaves5 同构：三轴范围都是 0..2π，因此每个轴都应取到各自独立的随机值。
    const std::optional<ParticlePreset> preset = parseParticlePreset(
        presetJson(
            64, 120.0, 0.0,
            QByteArrayLiteral(", \"initializer\": [{\"name\": \"lifetimerandom\", \"min\": 9, "
                              "\"max\": 9}, {\"name\": \"rotationrandom\", \"max\": "
                              "\"6.283 6.283 6.283\"}]")),
        &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem system(*preset, {}, 7);
    system.advanceSteps(1);
    QVERIFY(!system.particles().isEmpty());

    bool xVaries = false;
    bool yVaries = false;
    bool zVaries = false;
    for (const ParticleState& particle : system.particles())
    {
        QVERIFY(std::isfinite(particle.rotation.x()));
        QVERIFY(std::isfinite(particle.rotation.y()));
        QVERIFY(std::isfinite(particle.rotation.z()));
        QVERIFY(particle.rotation.x() >= 0.0F && particle.rotation.x() <= 6.2832F);
        QVERIFY(particle.rotation.y() >= 0.0F && particle.rotation.y() <= 6.2832F);
        QVERIFY(particle.rotation.z() >= 0.0F && particle.rotation.z() <= 6.2832F);
        xVaries = xVaries || particle.rotation.x() > 0.0F;
        yVaries = yVaries || particle.rotation.y() > 0.0F;
        zVaries = zVaries || particle.rotation.z() > 0.0F;
    }
    // 三个轴都取到了非零值：证明三轴各自独立随机，而不是只有 Z
    QVERIFY2(xVaries, "rotationrandom 的 X 轴应取到非零值");
    QVERIFY2(yVaries, "rotationrandom 的 Y 轴应取到非零值");
    QVERIFY2(zVaries, "rotationrandom 的 Z 轴应取到非零值");

    // 三轴若来自同一个标量（把一次抽样写进三个分量），各轴取值会处处相等；
    // 这里要求至少有一个粒子的三轴两两不同，才算真的逐轴独立
    bool pairwiseDistinct = false;
    for (const ParticleState& particle : system.particles())
    {
        const QVector3D& r = particle.rotation;
        pairwiseDistinct =
            pairwiseDistinct || (qAbs(r.x() - r.y()) > 0.01F && qAbs(r.y() - r.z()) > 0.01F &&
                                 qAbs(r.x() - r.z()) > 0.01F);
    }
    QVERIFY2(pairwiseDistinct, "至少应有一个粒子的三轴初角两两不同");
}

void ParticleSystemTest::simulate_angularVelocityRandom_isThreeAxis()
{
    QString error;
    // 三轴范围 -5..5，exponent 默认 1（均匀分布）
    const std::optional<ParticlePreset> preset = parseParticlePreset(
        presetJson(
            64, 120.0, 0.0,
            QByteArrayLiteral(", \"initializer\": [{\"name\": \"lifetimerandom\", \"min\": 9, "
                              "\"max\": 9}, {\"name\": \"angularvelocityrandom\", \"min\": "
                              "\"-5 -5 -5\", \"max\": \"5 5 5\"}]")),
        &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem system(*preset, {}, 9);
    system.advanceSteps(1);
    QVERIFY(!system.particles().isEmpty());

    bool xNonZero = false;
    bool yNonZero = false;
    bool zNonZero = false;
    for (const ParticleState& particle : system.particles())
    {
        const QVector3D& velocity = particle.angularVelocity;
        QVERIFY(std::isfinite(velocity.x()));
        QVERIFY(std::isfinite(velocity.y()));
        QVERIFY(std::isfinite(velocity.z()));
        QVERIFY(velocity.x() >= -5.0F && velocity.x() <= 5.0F);
        QVERIFY(velocity.y() >= -5.0F && velocity.y() <= 5.0F);
        QVERIFY(velocity.z() >= -5.0F && velocity.z() <= 5.0F);
        xNonZero = xNonZero || std::abs(velocity.x()) > 0.01F;
        yNonZero = yNonZero || std::abs(velocity.y()) > 0.01F;
        zNonZero = zNonZero || std::abs(velocity.z()) > 0.01F;
    }
    QVERIFY2(xNonZero, "angularvelocityrandom 的 X 轴应有非零角速度");
    QVERIFY2(yNonZero, "angularvelocityrandom 的 Y 轴应有非零角速度");
    QVERIFY2(zNonZero, "angularvelocityrandom 的 Z 轴应有非零角速度");

    bool pairwiseDistinct = false;
    for (const ParticleState& particle : system.particles())
    {
        const QVector3D& v = particle.angularVelocity;
        pairwiseDistinct =
            pairwiseDistinct || (qAbs(v.x() - v.y()) > 0.01F && qAbs(v.y() - v.z()) > 0.01F &&
                                 qAbs(v.x() - v.z()) > 0.01F);
    }
    QVERIFY2(pairwiseDistinct, "至少应有一个粒子的三轴角速度两两不同");

    // 大 exponent 把随机值推向区间下限：三轴范围 4..5、exponent 8 时理论均值 4 + 1/9 ≈ 4.11。
    // 每秒生成 240 颗、推进 60 步（1 秒）拿到数百个样本，均值才有判别力
    const std::optional<ParticlePreset> biased = parseParticlePreset(
        presetJson(512, 240.0, 0.0,
                   QByteArrayLiteral(", \"initializer\": [{\"name\": \"lifetimerandom\", \"min\": "
                                     "9, \"max\": 9}, {\"name\": \"angularvelocityrandom\", "
                                     "\"min\": \"4 4 4\", \"max\": \"5 5 5\", "
                                     "\"exponent\": 8}]")),
        &error);
    QVERIFY2(biased.has_value(), qPrintable(error));
    ParticleSystem biasedSystem(*biased, {}, 13);
    biasedSystem.advanceSteps(60);
    QVERIFY(biasedSystem.particles().size() >= 200);
    qreal sum = 0.0;
    for (const ParticleState& particle : biasedSystem.particles())
    {
        QVERIFY(particle.angularVelocity.x() >= 4.0F && particle.angularVelocity.x() <= 5.0F);
        sum += particle.angularVelocity.x();
    }
    const qreal mean = sum / static_cast<qreal>(biasedSystem.particles().size());
    QVERIFY2(mean < 4.35, "exponent 大于 1 时应让取值偏向区间下限");
}

void ParticleSystemTest::simulate_angularMovement_appliesForceAndDrag()
{
    QString error;
    // 初角速度在 X 轴为 2 弧度/秒；force 只作用在 Y 轴、drag 让角速度指数衰减。
    // 这样两个轴各自验证一条独立路径：X 轴只看初速度推进 + 阻尼，Y 轴只看 force 累积。
    const std::optional<ParticlePreset> preset = parseParticlePreset(
        presetJson(
            2, 60.0, 0.0,
            QByteArrayLiteral(", \"initializer\": [{\"name\": \"lifetimerandom\", \"min\": 9, "
                              "\"max\": 9}, {\"name\": \"angularvelocityrandom\", \"min\": "
                              "\"2 0 0\", \"max\": \"2 0 0\"}], \"operator\": "
                              "[{\"name\": \"angularmovement\", \"force\": \"0 4 0\", "
                              "\"drag\": 1}]")),
        &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    ParticleSystem system(*preset, {}, 3);
    system.advanceSteps(1);
    QCOMPARE(system.particles().size(), qsizetype{1});

    const qreal rotationBefore = system.particles().constFirst().rotation.x();
    const qreal velocityBefore = system.particles().constFirst().angularVelocity.x();
    QCOMPARE(velocityBefore, 2.0);
    // force 只作用在 Y 轴，起始 Y 角速度是 0
    QCOMPARE(system.particles().constFirst().angularVelocity.y(), 0.0);

    system.advanceSteps(60);
    const ParticleState& after = system.particles().constFirst();
    // X 轴：初角速度把旋转累加，drag 让角速度衰减但保持同号
    QVERIFY2(after.rotation.x() > rotationBefore, "角速度应累加进旋转");
    QVERIFY2(after.angularVelocity.x() < velocityBefore, "正 drag 应让角速度衰减");
    QVERIFY(after.angularVelocity.x() > 0.0F);
    // Y 轴：force 让角速度从 0 涨起来，并且旋转随之变化
    QVERIFY2(after.angularVelocity.y() > 0.0F, "force 应让该轴角速度从 0 增大");
    QVERIFY2(after.rotation.y() > 0.0F, "force 应让该轴旋转随之累积");
    // force 不应串到没有施加的 Z 轴
    QCOMPARE(after.angularVelocity.z(), 0.0F);
    QCOMPARE(after.rotation.z(), 0.0F);
}

void ParticleSystemTest::render_quadShrinksOnTiltedRotation()
{
    // 直接验证顶点生成：纯 Z 旋转不改变包围盒尺寸，绕 X / Y 倾斜则对应方向的跨度按 cos 收缩。
    // 这是「花瓣在空间里翻面」的可观测判据。
    const QSize texture(64, 64);
    const auto boundsFor = [&](const QVector3D& rotation, bool* ok)
    {
        ParticleState particle;
        particle.position = QVector3D(100.0F, 100.0F, 0.0F);
        particle.size = 40.0;
        particle.rotation = rotation;
        particle.color = QColor(Qt::white);
        QByteArray vertices;
        my_dock::wallpaper::scene::detail::appendParticleQuad(&vertices, particle, 1,
                                                              QSizeF(64.0, 64.0), texture, texture,
                                                              1.0, false, QColor(Qt::white), 1.0);
        *ok = vertices.size() == 6 * my_dock::wallpaper::rhi::kParticleVertexBytes;
        float minX = std::numeric_limits<float>::max();
        float maxX = std::numeric_limits<float>::lowest();
        float minY = std::numeric_limits<float>::max();
        float maxY = std::numeric_limits<float>::lowest();
        for (qsizetype offset = 0; offset < vertices.size();
             offset += my_dock::wallpaper::rhi::kParticleVertexBytes)
        {
            const auto* vertex =
                reinterpret_cast<const my_dock::wallpaper::scene::detail::ParticleVertex*>(
                    vertices.constData() + offset);
            minX = std::min(minX, vertex->x);
            maxX = std::max(maxX, vertex->x);
            minY = std::min(minY, vertex->y);
            maxY = std::max(maxY, vertex->y);
        }
        return QSizeF(maxX - minX, maxY - minY);
    };

    bool ok = false;
    const QSizeF flat = boundsFor(QVector3D(0.0F, 0.0F, 0.0F), &ok);
    QVERIFY(ok);
    QVERIFY(qAbs(flat.width() - 40.0) < 0.01);
    QVERIFY(qAbs(flat.height() - 40.0) < 0.01);

    // 只绕 Z 转 90°：仍是 40x40（只转不缩）
    const QSizeF spun = boundsFor(QVector3D(0.0F, 0.0F, 1.5707963F), &ok);
    QVERIFY(ok);
    QVERIFY(qAbs(spun.width() - 40.0) < 0.01);
    QVERIFY(qAbs(spun.height() - 40.0) < 0.01);

    // 绕 X 倾斜 60°：高度按 cos(60°) = 0.5 收缩，宽度不变
    const QSizeF tiltedX = boundsFor(QVector3D(1.0471976F, 0.0F, 0.0F), &ok);
    QVERIFY(ok);
    QVERIFY2(qAbs(tiltedX.width() - 40.0) < 0.05, "绕 X 倾斜不应改变宽度");
    QVERIFY2(qAbs(tiltedX.height() - 20.0) < 0.05, "绕 X 倾斜 60 度后高度应为一半");

    // 绕 Y 倾斜 60°：宽度按 cos 收缩，高度不变
    const QSizeF tiltedY = boundsFor(QVector3D(0.0F, 1.0471976F, 0.0F), &ok);
    QVERIFY(ok);
    QVERIFY2(qAbs(tiltedY.width() - 20.0) < 0.05, "绕 Y 倾斜 60 度后宽度应为一半");
    QVERIFY2(qAbs(tiltedY.height() - 40.0) < 0.05, "绕 Y 倾斜不应改变高度");
}

QTEST_GUILESS_MAIN(ParticleSystemTest)

#include "tst_particlesystem.moc"
