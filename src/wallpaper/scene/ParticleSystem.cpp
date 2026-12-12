/**
 * @file   ParticleSystem.cpp
 * @brief  粒子模拟实现（口径与近似说明见头文件）。
 */
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include <QVector3D>

#include "wallpaper/format/JsonValues.hpp"
#include "wallpaper/scene/ParticleSystem.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
/// 模拟的固定步长（秒）：逐帧推进与整段重放都按它走，保证同种子得到同一串粒子。
constexpr qreal kFixedStepSeconds = 1.0 / 60.0;

/// 单次 `advance()` 最多推进的时间（秒）：掉帧时宁可慢放，也不要一次补完半小时。
constexpr qreal kMaxAdvanceSeconds = 30.0;

/// preset 没给 `gravity` 时的默认重力（像素/秒²）：WE 的 Movement 算子默认零重力，只有显式写了
/// `gravity` 才施加加速度。这里必须跟 WE 一致——壁纸普遍按「初速度 + 长寿命」设计匀速飘落，
/// 擅自加上重力会让粒子一两秒内飞出画面，看起来就是「不循环」。
constexpr qreal kDefaultGravity = 0.0;

/// `sizerandom` 的值换算成四边形宽度的系数：WE 的尺寸值是「四边形宽度的两倍」，
/// 所以宽度 = 值 × instanceoverride.size / 2。依据两条独立证据：
/// - linux-wallpaperengine 的 createSizeRandomInitializer 就是
///   `(min + pow(t, exponent) * (max - min)) * instanceOverride.size / 2`；
/// - 和 WE 实拍（3840x2160 桌面）逐处比对时，我们不除 2 的花瓣宽度约为 WE 的两倍。
constexpr qreal kSizeValueToWidth = 0.5;

/**
 * @brief 读实数参数。
 * @param value 参数值。
 * @param fallback 读不到时的回退值。
 * @return 实数。
 */
qreal realParam(const QJsonValue& value, qreal fallback)
{
    if (value.isDouble())
    {
        return value.toDouble();
    }
    if (value.isString())
    {
        bool ok = false;
        const qreal parsed = value.toString().toDouble(&ok);
        return ok ? parsed : fallback;
    }
    return fallback;
}

/**
 * @brief 读向量参数（与 scene / 材质层共用 `format::detail::toVector3()` 的解析规则）。
 * @param value 参数值。
 * @param fallback 读不到时的回退值。
 * @return 向量。
 */
QVector3D vectorParam(const QJsonValue& value, const QVector3D& fallback)
{
    return format::detail::toVector3(value, fallback);
}

}  // namespace

qint32 particleSpriteFrame(qreal age, qreal lifetime, qint32 frames, qreal sequenceMultiplier)
{
    const qint32 frameCount = qMax(1, frames);
    if (frameCount <= 1)
    {
        return 0;
    }
    const qreal progress = lifetime > 0.0 ? qBound(0.0, age / lifetime, 1.0) : 0.0;
    const qreal cycles = qMax(1.0, static_cast<qreal>(frameCount) * sequenceMultiplier);
    // 先取模再转整型：sequencemultiplier 来自文件，超大时直接转换是未定义行为
    const qreal wrapped = std::fmod(progress * cycles, static_cast<qreal>(frameCount));
    return qBound(0, static_cast<qint32>(wrapped), frameCount - 1);
}

QList<qreal> particleEmitterRates(const format::ParticlePreset& preset)
{
    QList<qreal> rates;
    rates.reserve(preset.emitters.size());
    for (const format::ParticleEmitter& emitter : preset.emitters)
    {
        rates.append(qMax(0.0, emitter.rate));
    }
    return rates;
}

ParticleSystem::ParticleSystem(format::ParticlePreset preset,
                               format::ParticleInstanceOverride instance, quint32 seed)
    : m_preset(std::move(preset)), m_instance(instance), m_random(seed)
{
    // 实例覆盖先乘到规模参数上：count 决定上限；rate 在这里一次乘进 m_rates，之后每步直接用
    // 倍率来自文件，先夹到 qint32 范围内再取整，避免超大值溢出
    const qreal requested = qBound(0.0, static_cast<qreal>(m_preset.maxCount) * m_instance.count,
                                   static_cast<qreal>(std::numeric_limits<qint32>::max()));
    m_requestedMax = static_cast<qint32>(std::llround(requested));
    m_simulatedMax = qMin(m_requestedMax, kMaxSimulatedParticles);
    m_spawnCredit.fill(0.0, m_preset.emitters.size());
    m_rates = particleEmitterRates(m_preset);
    for (qreal& rate : m_rates)
    {
        rate *= m_instance.rate;
    }
    for (const format::ParticleEmitter& emitter : m_preset.emitters)
    {
        if (emitter.name != QStringLiteral("sphererandom"))
        {
            noteUnsupported(emitter.name);
        }
    }
    for (const format::ParticleInitializer& initializer : m_preset.initializers)
    {
        static const QStringList supported{
            QStringLiteral("lifetimerandom"),         QStringLiteral("sizerandom"),
            QStringLiteral("velocityrandom"),         QStringLiteral("colorrandom"),
            QStringLiteral("rotationrandom"),         QStringLiteral("angularvelocityrandom"),
            QStringLiteral("turbulentvelocityrandom")};
        if (!supported.contains(initializer.name))
        {
            noteUnsupported(initializer.name);
        }
    }
    for (const format::ParticleOperator& op : m_preset.operators)
    {
        if (op.name == QStringLiteral("movement"))
        {
            OperatorParam param;
            param.kind = OperatorParam::Kind::Movement;
            param.gravity = vectorParam(op.values.value(QStringLiteral("gravity")),
                                        QVector3D(0.0F, static_cast<float>(kDefaultGravity), 0.0F));
            param.drag = qMax(0.0, realParam(op.values.value(QStringLiteral("drag")), 0.0));
            m_operatorParams.append(param);
        }
        else if (op.name == QStringLiteral("alphafade"))
        {
            OperatorParam param;
            param.kind = OperatorParam::Kind::AlphaFade;
            param.fadeIn =
                qBound(0.0, realParam(op.values.value(QStringLiteral("fadeintime")), 0.1), 1.0);
            param.fadeOut =
                qBound(0.0, realParam(op.values.value(QStringLiteral("fadeouttime")), 0.9), 1.0);
            m_operatorParams.append(param);
        }
        else if (op.name == QStringLiteral("angularmovement"))
        {
            OperatorParam param;
            param.kind = OperatorParam::Kind::AngularMovement;
            param.force = vectorParam(op.values.value(QStringLiteral("force")), QVector3D());
            param.drag = qMax(0.0, realParam(op.values.value(QStringLiteral("drag")), 0.0));
            m_operatorParams.append(param);
        }
        else
        {
            noteUnsupported(op.name);
        }
    }
    for (const QString& renderer : m_preset.renderers)
    {
        if (renderer != QStringLiteral("sprite"))
        {
            noteUnsupported(renderer);
        }
    }
    // 预热：让打开时空中已经有粒子（按整数步预热，重放时步数可精确复现）。
    // starttime 来自外部 preset，必须夹住，否则一个巨大的值会在构造时同步跑上百万步
    const qreal prewarmSeconds = qMin(qMax(0.0, m_preset.startTime), kMaxAdvanceSeconds);
    advanceSteps(static_cast<qint32>(std::llround(prewarmSeconds / kFixedStepSeconds)));
}

void ParticleSystem::advance(qreal seconds)
{
    if (!(seconds > 0.0))
    {
        return;
    }
    m_stepRemainder += qMin(seconds, kMaxAdvanceSeconds);
    while (m_stepRemainder >= kFixedStepSeconds)
    {
        m_stepRemainder -= kFixedStepSeconds;
        step(kFixedStepSeconds);
    }
}

void ParticleSystem::advanceSteps(qint32 steps)
{
    for (qint32 index = 0; index < steps; ++index)
    {
        step(kFixedStepSeconds);
    }
}

void ParticleSystem::step(qreal step)
{
    ++m_steps;
    {
        // 先演化已有粒子，再生成新粒子：新粒子从 age 0 开始，不会在同一子步里被老化
        for (qsizetype index = 0; index < m_particles.size();)
        {
            ParticleState& particle = m_particles[index];
            particle.age += step;
            if (particle.age >= particle.lifetime)
            {
                m_particles.removeAt(index);
                continue;
            }
            integrate(particle, step);
            ++index;
        }
        for (qsizetype index = 0; index < m_preset.emitters.size(); ++index)
        {
            const format::ParticleEmitter& emitter = m_preset.emitters.at(index);
            // 未实现的发射器不生成粒子：信用照常消耗，避免按错误类型画出粒子
            m_spawnCredit[index] = qMin(m_spawnCredit[index] + m_rates.at(index) * step,
                                        static_cast<qreal>(qMax(1, m_simulatedMax)));
            if (emitter.name != QStringLiteral("sphererandom"))
            {
                m_spawnCredit[index] = std::fmod(m_spawnCredit[index], 1.0);
                continue;
            }
            while (m_spawnCredit[index] >= 1.0)
            {
                m_spawnCredit[index] -= 1.0;
                if (m_particles.size() < m_simulatedMax)
                {
                    spawn(emitter);
                }
            }
        }
    }
}

void ParticleSystem::integrate(ParticleState& particle, qreal seconds)
{
    for (const OperatorParam& op : m_operatorParams)
    {
        switch (op.kind)
        {
            case OperatorParam::Kind::Movement:
            {
                particle.velocity += op.gravity * static_cast<float>(seconds);
                if (op.drag > 0.0)
                {
                    particle.velocity *= static_cast<float>(std::exp(-op.drag * seconds));
                }
                break;
            }
            case OperatorParam::Kind::AngularMovement:
            {
                // 三个轴各自独立：角速度推进旋转，force 施角加速度，drag 让角速度指数衰减。
                // 初角速度在初始化时已乘过实例 speed 倍率，这里与 `Movement` 算子一致不再重复乘
                // （重复乘会让 speed 对演化速率产生平方效应）
                particle.rotation += particle.angularVelocity * static_cast<float>(seconds);
                particle.angularVelocity += op.force * static_cast<float>(seconds);
                if (op.drag > 0.0)
                {
                    particle.angularVelocity *= static_cast<float>(std::exp(-op.drag * seconds));
                }
                // 逐轴折算回 [-π, π]：不折的话长时间运行后 sin/cos 的精度会退化
                constexpr float kTwoPi = 6.283185307179586F;
                constexpr float kPi = 3.141592653589793F;
                std::array<float, 3> axes{particle.rotation.x(), particle.rotation.y(),
                                          particle.rotation.z()};
                for (float& axis : axes)
                {
                    if (!std::isfinite(axis))
                    {
                        axis = 0.0F;
                        continue;
                    }
                    axis = std::fmod(axis, kTwoPi);
                    if (axis > kPi)
                    {
                        axis -= kTwoPi;
                    }
                    else if (axis < -kPi)
                    {
                        axis += kTwoPi;
                    }
                }
                particle.rotation = QVector3D(axes.at(0), axes.at(1), axes.at(2));
                break;
            }
            case OperatorParam::Kind::AlphaFade:
            {
                const qreal progress =
                    particle.lifetime > 0.0 ? particle.age / particle.lifetime : 1.0;
                qreal alpha = 1.0;
                if (op.fadeIn > 0.0 && progress < op.fadeIn)
                {
                    alpha = progress / op.fadeIn;
                }
                if (op.fadeOut < 1.0 && progress > op.fadeOut)
                {
                    alpha = qMin(alpha, (1.0 - progress) / qMax(1e-3, 1.0 - op.fadeOut));
                }
                particle.alpha = qBound(0.0, alpha, 1.0);
                break;
            }
        }
    }
    // 湍流按正弦扰动叠加到位移上：不改变速度方向，只让轨迹摆动
    particle.position += (particle.velocity +
                          particle.turbulence * static_cast<float>(std::sin(particle.age * 2.0))) *
                         static_cast<float>(seconds);
}

void ParticleSystem::spawn(const format::ParticleEmitter& emitter)
{
    ParticleState particle;
    particle.lifetime = 1.0;

    // 生成位置：球内随机点，按 directions 逐轴缩放（`1 0.1 1` 这类 preset 用来压扁云团）
    const qreal distanceMin = qMax(0.0, emitter.distanceMin);
    const qreal distanceMax = qMax(distanceMin, emitter.distanceMax);
    particle.frameSeed = uniform(0.0, 1.0);
    const qreal radius = uniform(distanceMin, distanceMax);
    const qreal theta = uniform(0.0, 6.283185307179586);
    const qreal phi = uniform(-1.0, 1.0);
    const qreal ring = std::sqrt(qMax(0.0, 1.0 - phi * phi));
    particle.position =
        emitter.origin +
        QVector3D(static_cast<float>(radius * ring * std::cos(theta) * emitter.directions.x()),
                  static_cast<float>(radius * phi * emitter.directions.y()),
                  static_cast<float>(radius * ring * std::sin(theta) * emitter.directions.z()));

    for (const format::ParticleInitializer& initializer : m_preset.initializers)
    {
        const QJsonObject& values = initializer.values;
        if (initializer.name == QStringLiteral("lifetimerandom"))
        {
            const qreal minValue = realParam(values.value(QStringLiteral("min")), 1.0);
            const qreal maxValue = realParam(values.value(QStringLiteral("max")), minValue);
            particle.lifetime =
                qMax(0.001, uniform(qMin(minValue, maxValue), qMax(minValue, maxValue)));
        }
        else if (initializer.name == QStringLiteral("sizerandom"))
        {
            const qreal minValue = realParam(values.value(QStringLiteral("min")), 1.0);
            const qreal maxValue = realParam(values.value(QStringLiteral("max")), minValue);
            const qreal exponent =
                qMax(0.01, realParam(values.value(QStringLiteral("exponent")), 1.0));
            const qreal bias = std::pow(unit(), exponent);
            // sizerandom 的值是四边形宽度的两倍（WE 与 linux-wallpaperengine 都在此处除以 2）
            particle.size = (minValue + (maxValue - minValue) * bias) * kSizeValueToWidth;
        }
        else if (initializer.name == QStringLiteral("velocityrandom"))
        {
            const QVector3D minValue =
                vectorParam(values.value(QStringLiteral("min")), QVector3D());
            const QVector3D maxValue = vectorParam(values.value(QStringLiteral("max")), minValue);
            particle.velocity = QVector3D(static_cast<float>(uniform(minValue.x(), maxValue.x())),
                                          static_cast<float>(uniform(minValue.y(), maxValue.y())),
                                          static_cast<float>(uniform(minValue.z(), maxValue.z())));
        }
        else if (initializer.name == QStringLiteral("colorrandom"))
        {
            const QVector3D minValue =
                vectorParam(values.value(QStringLiteral("min")), QVector3D(255.0F, 255.0F, 255.0F));
            const QVector3D maxValue = vectorParam(values.value(QStringLiteral("max")), minValue);
            const qreal red =
                uniform(qMin(minValue.x(), maxValue.x()), qMax(minValue.x(), maxValue.x()));
            const qreal green =
                uniform(qMin(minValue.y(), maxValue.y()), qMax(minValue.y(), maxValue.y()));
            const qreal blue =
                uniform(qMin(minValue.z(), maxValue.z()), qMax(minValue.z(), maxValue.z()));
            particle.color = QColor(static_cast<qint32>(qBound(0.0, red, 255.0)),
                                    static_cast<qint32>(qBound(0.0, green, 255.0)),
                                    static_cast<qint32>(qBound(0.0, blue, 255.0)));
        }
        else if (initializer.name == QStringLiteral("rotationrandom"))
        {
            // WE 的 rotationrandom 是逐轴随机的三维初角（绕 X / Y / Z），乘实例的 speed 倍率
            const QVector3D minValue =
                vectorParam(values.value(QStringLiteral("min")), QVector3D());
            const QVector3D maxValue = vectorParam(values.value(QStringLiteral("max")), minValue);
            particle.rotation =
                QVector3D(static_cast<float>(uniform(std::min(minValue.x(), maxValue.x()),
                                                     std::max(minValue.x(), maxValue.x()))),
                          static_cast<float>(uniform(std::min(minValue.y(), maxValue.y()),
                                                     std::max(minValue.y(), maxValue.y()))),
                          static_cast<float>(uniform(std::min(minValue.z(), maxValue.z()),
                                                     std::max(minValue.z(), maxValue.z())))) *
                static_cast<float>(m_instance.speed);
        }
        else if (initializer.name == QStringLiteral("angularvelocityrandom"))
        {
            // 逐轴随机角速度，`exponent` 做分布偏置（1 = 均匀，趋 0 偏向 max，≥2 偏向 min）
            const QVector3D minValue =
                vectorParam(values.value(QStringLiteral("min")), QVector3D());
            const QVector3D maxValue = vectorParam(values.value(QStringLiteral("max")), minValue);
            const qreal exponent =
                qMax(0.01, realParam(values.value(QStringLiteral("exponent")), 1.0));
            const std::array<qreal, 3> lows{std::min(minValue.x(), maxValue.x()),
                                            std::min(minValue.y(), maxValue.y()),
                                            std::min(minValue.z(), maxValue.z())};
            const std::array<qreal, 3> highs{std::max(minValue.x(), maxValue.x()),
                                             std::max(minValue.y(), maxValue.y()),
                                             std::max(minValue.z(), maxValue.z())};
            std::array<float, 3> velocities{0.0F, 0.0F, 0.0F};
            for (size_t axis = 0; axis < velocities.size(); ++axis)
            {
                const qreal bias = std::pow(unit(), exponent);
                const qreal value = lows.at(axis) + (highs.at(axis) - lows.at(axis)) * bias;
                velocities.at(axis) = static_cast<float>(value * m_instance.speed);
            }
            particle.angularVelocity =
                QVector3D(velocities.at(0), velocities.at(1), velocities.at(2));
        }
        else if (initializer.name == QStringLiteral("turbulentvelocityrandom"))
        {
            const qreal speedMin = realParam(values.value(QStringLiteral("speedmin")), 0.0);
            const qreal speedMax = realParam(values.value(QStringLiteral("speedmax")), speedMin);
            const qreal speed = uniform(qMin(speedMin, speedMax), qMax(speedMin, speedMax));
            const qreal phiRandom = uniform(-1.0, 1.0);
            const qreal thetaRandom = uniform(0.0, 6.283185307179586);
            const qreal ringRandom = std::sqrt(qMax(0.0, 1.0 - phiRandom * phiRandom));
            particle.turbulence =
                QVector3D(static_cast<float>(speed * ringRandom * std::cos(thetaRandom)),
                          static_cast<float>(speed * phiRandom * 0.25),
                          static_cast<float>(speed * ringRandom * std::sin(thetaRandom)));
        }
    }
    // 实例覆盖：寿命、尺寸与速度按倍率缩放（WE 的 IParticleSystemInstance 语义）
    particle.lifetime = qMax(0.001, particle.lifetime * m_instance.lifetime);
    particle.size *= m_instance.size;
    particle.velocity *= static_cast<float>(m_instance.speed);
    particle.turbulence *= static_cast<float>(m_instance.speed);
    // 有淡入的粒子出生时透明，避免第一帧闪一下
    for (const OperatorParam& op : m_operatorParams)
    {
        if (op.kind == OperatorParam::Kind::AlphaFade)
        {
            particle.alpha = op.fadeIn > 0.0 ? 0.0 : 1.0;
        }
    }
    m_particles.append(particle);
}

bool ParticleSystem::animated() const
{
    for (const format::ParticleEmitter& emitter : m_preset.emitters)
    {
        if (emitter.rate * m_instance.rate > 0.0)
        {
            return true;
        }
    }
    return false;
}

bool ParticleSystem::usesSpriteRenderer() const
{
    return m_preset.renderers.contains(QStringLiteral("sprite"));
}

qreal ParticleSystem::uniform(qreal minValue, qreal maxValue)
{
    if (!(maxValue > minValue))
    {
        return minValue;
    }
    return minValue + (maxValue - minValue) * unit();
}

qreal ParticleSystem::unit()
{
    return std::uniform_real_distribution<qreal>(0.0, 1.0)(m_random);
}

void ParticleSystem::noteUnsupported(const QString& name)
{
    if (!name.isEmpty() && !m_unsupported.contains(name))
    {
        m_unsupported.append(name);
    }
}
}  // namespace my_dock::wallpaper::scene
