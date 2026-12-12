/**
 * @file   ParticleSystem.hpp
 * @brief  WE 场景粒子的 CPU 模拟：按 preset 生成、演化粒子，供渲染层逐帧取快照。
 *
 * @details
 * 求值顺序与 WE 一致：生成时按 `initializer[]` 的**作者顺序**逐条赋初值，之后每帧按
 * `operator[]` 的作者顺序逐条演化；每个发射器按自己的 `rate` 独立生成（累计小数部分，
 * 不丢生成量）。
 *
 * 已实现的部分（本机壁纸 3394688278 用到的那套）：
 * - 发射器：`sphererandom`（球内随机取点，`distancemin` / `distancemax` 控制半径）；
 * - 初始化器：`lifetimerandom`、`sizerandom`（含 `exponent` 偏置）、`velocityrandom`、
 *   `colorrandom`、`rotationrandom`、`angularvelocityrandom`、`turbulentvelocityrandom`；
 * - 算子：`movement`（速度 + 重力 + 阻尼）、`alphafade`（按寿命比例淡入淡出）、
 *   `angularmovement`（角速度累积 + 角加速度 + 阻尼，逐轴独立）；
 * - 渲染器：`sprite`。
 *
 * 其它名字不报错，记进 `unsupported()` 由调用方告警；未知初始化器 / 算子直接跳过，
 * 画面按已实现的部分继续动。
 *
 * @note 参数语义没有权威文档，湍流与阻尼按观感近似，不保证与 WE 逐帧一致。
 *       模拟粒子数另有上限 kMaxSimulatedParticles：maxcount 更大的 preset 只模拟前这么多个，
 *       多出来的部分不生成（保留在 	runcated() 里供调用方告警）。
 *       模拟是纯 CPU、可注入种子的确定性逻辑，便于单测。
 */
#pragma once

#include <QColor>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <array>
#include <random>
#include <utility>

#include <QVector3D>

#include "wallpaper/format/ParticleDocument.hpp"

namespace my_dock::wallpaper::scene
{
/// 同时模拟的粒子数上限：preset 的 `maxcount` 可能很大（WE 内置示例到 25000），模拟层只跑这么多。
inline constexpr qint32 kMaxSimulatedParticles = 2048;
/**
 * @brief 一个存活粒子的状态。
 */
struct ParticleState
{
    QVector3D position;    ///< 位置（像素，y 向上）
    qreal frameSeed{0.0};  ///< 出生时取的随机数 [0,1)，`randomframe` 模式用它选固定帧
    QVector3D velocity;    ///< 速度（像素/秒）
    QVector3D turbulence;  ///< 湍流速度（像素/秒）
    qreal age{0.0};        ///< 已存活时间（秒）
    qreal lifetime{1.0};   ///< 寿命（秒）
    qreal size{1.0};       ///< 边长（像素）
    /**
     * @brief 当前的三维旋转（弧度，绕 X / Y / Z 轴）。
     * @note WE 的粒子旋转是三个独立分量：Z 是画面内旋转，X / Y 让贴片绕水平 / 竖直轴翻面。
     *       贴片的两个基向量由这三个角合成（见 `appendParticleQuad()`），因此花瓣会像在空间里
     *       翻滚，而不是只在画面上转圈。
     */
    QVector3D rotation;
    QVector3D angularVelocity;  ///< 角速度（弧度/秒，逐轴独立）
    qreal alpha{1.0};           ///< 当前透明度 0..1（由 alphafade 算子算出）
    QColor color{Qt::white};    ///< 当前颜色
};

/**
 * @brief 一个粒子系统的模拟器。
 */
class ParticleSystem
{
public:
    /**
     * @brief 用 preset 构造，并按 `starttime` 预热（打开时空中已有粒子）。
     * @param preset 已解析的 preset。
     * @param instance 实例覆盖倍率（`instanceoverride`）：1.0 表示该项不改。
     * @param seed 随机种子（同种子同结果，便于单测）。
     */
    explicit ParticleSystem(format::ParticlePreset preset,
                            format::ParticleInstanceOverride instance = {}, quint32 seed = 0);

    /**
     * @brief 按固定步长推进指定步数。
     * @param steps 步数；0 或负数直接忽略。
     * @note 渲染层用这个接口按「场景时间应走到第几步」推进，逐帧推进与整段重放走完全相同的步序列，
     *       同一 timeMs 的结果逐像素一致。
     */
    void advanceSteps(qint32 steps);

    /**
     * @brief 已经推进的固定步数（含构造时的预热）。
     * @return 步数。
     */
    qint32 steps() const
    {
        return m_steps;
    }

    /**
     * @brief 推进模拟。
     * @param seconds 时间增量（秒）；负数与 0 直接忽略。
     * @note 内部固定按 `kFixedStepSeconds` 步进，不足一步的余量留到下次调用：这样「逐帧小步推进」
     *       与「从 0 重放一大段」得到完全相同的粒子序列（同种子同结果），时间回退后画面不会换一批。
     *       单次调用最多累积 30 秒；构造函数的预热按 `preset.startTime` 走，同样夹在 30 秒以内。
     */
    void advance(qreal seconds);

    /**
     * @brief 当前存活的粒子。
     * @return 粒子列表（顺序稳定，便于渲染层复用顶点缓冲）。
     */
    const QList<ParticleState>& particles() const
    {
        return m_particles;
    }

    /**
     * @brief 粒子数上限。
     * @return `min(覆盖倍率作用后的 maxcount, kMaxSimulatedParticles)`。
     */
    qint32 maxCount() const
    {
        return m_simulatedMax;
    }

    /**
     * @brief 覆盖倍率作用后的 `maxcount` 是否被模拟上限截断（由调用方告警）。
     * @return 被截断时返回 true。
     */
    bool truncated() const
    {
        return m_simulatedMax < m_requestedMax;
    }

    /**
     * @brief 是否会产生动画。
     * @return 有发射器、且至少一个发射器 `rate × instanceoverride.rate` 大于 0 时返回 true。
     */
    bool animated() const;

    /**
     * @brief 模拟器跳过的名字（未实现的发射器 / 初始化器 / 算子 / 渲染器）。
     * @return 名字列表，去重后按首次出现顺序排列。
     */
    const QStringList& unsupported() const
    {
        return m_unsupported;
    }

    /**
     * @brief 是否用 sprite 渲染器绘制。
     * @return `renderer` 里包含 `sprite` 时返回 true。
     */
    bool usesSpriteRenderer() const;

private:
    /**
     * @brief 按固定步长推进已有粒子并生成新粒子。
     * @param seconds 步长（秒）；调用方只会传 `kFixedStepSeconds`。
     */
    void step(qreal seconds);

    /**
     * @brief 生成一个粒子（按初始化器作者顺序赋值）。
     * @param emitter 发射器。
     */
    void spawn(const format::ParticleEmitter& emitter);

    /**
     * @brief 取 [minValue, maxValue] 之间的均匀随机数。
     */
    qreal uniform(qreal minValue, qreal maxValue);

    /**
     * @brief 取 [0, 1) 的均匀随机数。
     */
    qreal unit();

    /**
     * @brief 记录一个未实现的名字（去重）。
     * @param name 名字。
     */
    void noteUnsupported(const QString& name);

    /**
     * @brief 演化一个粒子一帧。
     * @param particle 粒子。
     * @param seconds 时间增量。
     */
    void integrate(ParticleState& particle, qreal seconds);

    /**
     * @brief 解析后的算子参数：构造时读一次，避免每帧每粒子重新解析 JSON。
     */
    struct OperatorParam
    {
        enum class Kind
        {
            Movement,        ///< movement：速度 + 重力 + 阻尼
            AlphaFade,       ///< alphafade：按寿命比例淡入淡出
            AngularMovement  ///< angularmovement：角速度推进 + 角加速度 + 阻尼，逐轴独立
        };
        Kind kind{Kind::Movement};  ///< 算子种类
        QVector3D gravity;          ///< 重力（像素/秒²）
        QVector3D force;            ///< angularmovement 的角加速度（弧度/秒²，逐轴独立）
        qreal drag{0.0};            ///< 阻尼系数
        qreal fadeIn{0.0};          ///< 淡入占寿命的比例
        qreal fadeOut{1.0};         ///< 淡出开始的寿命比例
    };

    format::ParticlePreset m_preset;              ///< preset
    format::ParticleInstanceOverride m_instance;  ///< 实例覆盖倍率
    QList<ParticleState> m_particles;             ///< 存活粒子
    QList<qreal> m_spawnCredit;                   ///< 每个发射器累计的生成量（小数部分不丢）
    QList<qreal> m_rates;                         ///< 每个发射器每秒生成量（已乘实例倍率）
    qreal m_stepRemainder{0.0};                   ///< 不足一个固定步长的余量（留到下次推进）
    qint32 m_steps{0};                            ///< 已推进的固定步数（含预热）
    QList<OperatorParam> m_operatorParams;        ///< 解析后的算子
    QStringList m_unsupported;                    ///< 未实现的名字

    qint32 m_simulatedMax{0};  ///< 实际模拟上限（见 `kMaxSimulatedParticles`）
    qint32 m_requestedMax{0};  ///< 覆盖倍率作用后的最大粒子数（截断前）
    std::mt19937 m_random;     ///< 随机源（固定种子）
};

/**
 * @brief 按 WE 的口径算出粒子某一时刻该显示雪碧图的哪一帧。
 * @param age 粒子年龄（秒）。
 * @param lifetime 寿命（秒）。
 * @param frames 帧数。
 * @param sequenceMultiplier preset 的 `sequencemultiplier`（让整段动画在寿命里循环几次）。
 * @return 帧号 0..frames-1。
 * @note WE 的粒子着色器用 `floor(frac(age / lifetime) * 有效帧数)` 取帧，有效帧数 =
 *       帧数 × sequencemultiplier，超出后对帧数取模（所以会循环）。这里把 `age / lifetime`
 *       夹到 0..1（粒子回收时不会超出），有效帧数至少为 1，其余与 WE 一致。
 */
qint32 particleSpriteFrame(qreal age, qreal lifetime, qint32 frames, qreal sequenceMultiplier);

/**
 * @brief 按 preset 预先算好的每发射器"每秒生成量"。
 * @param preset preset。
 * @return 与 `preset.emitters` 等长的速率列表。
 */
QList<qreal> particleEmitterRates(const format::ParticlePreset& preset);
}  // namespace my_dock::wallpaper::scene