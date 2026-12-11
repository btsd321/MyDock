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
#include <optional>

#include "wallpaper/format/ParticleDocument.hpp"
#include "wallpaper/scene/ParticleSystem.hpp"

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

QTEST_GUILESS_MAIN(ParticleSystemTest)

#include "tst_particlesystem.moc"
