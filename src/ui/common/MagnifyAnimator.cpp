/**
 * @file   MagnifyAnimator.cpp
 * @brief  放大动画器的实现：5ms 精确定时器驱动两根弹簧，收敛后自动停表。
 *
 * @details
 * 每帧只做三件事：读真实流逝时间当 dt、推进光标与强度两根弹簧、收敛后停表并上报。
 * 布局与绘制留给宿主：本类不认识图标、槽位或窗口，因此两个宿主可以完全共用。
 *
 * @note 定时器只在「至少一根弹簧未收敛」时运行；光标停住、强度到位后立刻停表，
 *       dock 静止时不会多出任何一次唤醒。
 */
#include <algorithm>
#include <cmath>

#include "ui/common/MagnifyAnimator.hpp"

namespace my_dock::ui
{
namespace
{
/**
 * @brief 把光标夹到宿主给定的主轴区间。
 * @param cursor   光标位置。
 * @param minValue 区间下端；NaN 表示这一侧不夹取。
 * @param maxValue 区间上端；NaN 表示这一侧不夹取。
 * @return 夹取后的位置；cursor 非有限时落到 minValue（或 0）。
 */
qreal clampCursor(qreal cursor, qreal minValue, qreal maxValue)
{
    qreal result = cursor;
    if (!std::isfinite(result))
    {
        // 非法光标落到区间下端：把 NaN 带进弹簧会让两根弹簧一起失效
        result = std::isfinite(minValue) ? minValue : 0.0;
    }
    if (std::isfinite(minValue) && result < minValue)
    {
        result = minValue;
    }
    if (std::isfinite(maxValue) && result > maxValue)
    {
        result = maxValue;
    }
    return result;
}

/**
 * @brief 把放大强度夹到 [0, 1]。
 * @param amount 原始强度。
 * @return 合法强度；非有限值按 0 处理。
 */
qreal clampAmount(qreal amount)
{
    if (!std::isfinite(amount))
    {
        return 0.0;
    }
    return std::clamp<qreal>(amount, 0.0, 1.0);
}
/// 吸附判定用的换算帧长（秒）：速度容差 = 位置容差 / 它，即「再跑一帧也走不出位置容差」。
constexpr qreal kSettleFrameSeconds = 1.0 / 60.0;

/**
 * @brief 由位置容差推出速度容差：一帧（kSettleFrameSeconds）内走不出位置容差即视为停住。
 * @param positionEpsilon 位置容差（像素或 0..1 强度）。
 * @return 速度容差（单位 / 秒）。
 * @note 是**除**不是乘：写成 `positionEpsilon * kSettleFrameSeconds` 会把判据收紧 3600 倍
 *       （0.05px 对应 0.00083px/s），弹簧尾巴要多跑几百毫秒才肯停表。
 */
qreal settleVelocityEpsilon(qreal positionEpsilon)
{
    return positionEpsilon / kSettleFrameSeconds;
}
}  // namespace

MagnifyAnimator::MagnifyAnimator(QObject* parent) : QObject(parent)
{
    // 精确定时器：普通定时器在 Windows 上会被系统计时器分辨率（约 15.6ms）拖成 15ms 一帧，
    // 5ms 的设定值形同虚设，动画会明显一顿一顿
    m_timer.setInterval(kTickMs);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &MagnifyAnimator::tick);
}

void MagnifyAnimator::setFrameIntervalMs(qint32 intervalMs)
{
    // 弹簧用真实流逝时间推进，改节拍只影响「多久算一次」与流畅度，不改动画总时长。
    // 夹到 1–40ms：0 会让定时器空转，过大则放大过程肉眼可见地一顿一顿
    const qint32 clamped = qBound<qint32>(1, intervalMs, 40);
    if (m_timer.interval() == clamped)
    {
        return;
    }
    m_timer.setInterval(clamped);
    // 已经在跑时 setInterval() 会按新节拍继续；没跑说明已收敛，不必重启
}

void MagnifyAnimator::setCursor(qreal cursor, qreal minValue, qreal maxValue)
{
    const qreal target = clampCursor(cursor, minValue, maxValue);
    const bool alreadySettled = dock::springSettled(m_cursor, kCursorSettleEpsilon,
                                                    settleVelocityEpsilon(kCursorSettleEpsilon));
    if (alreadySettled && std::abs(m_cursor.value - target) < kCursorSnapEpsilon)
    {
        // 静止状态下的亚像素抖动直接吸附：让弹簧跟着抖，整条图标会持续轻微晃动
        m_cursor.value = target;
        m_cursor.target = target;
        m_cursor.velocity = 0.0;
        return;
    }
    m_cursor.target = target;
    startTicking();
}

void MagnifyAnimator::setAmount(qreal amount)
{
    const qreal target = clampAmount(amount);
    if (qFuzzyCompare(target + 1.0, m_amount.target + 1.0))
    {
        // 目标没变：动画已经在朝它收敛，重启定时器只会让它原地重跑
        return;
    }

    const bool alreadySettled = dock::springSettled(m_amount, kAmountSettleEpsilon,
                                                    settleVelocityEpsilon(kAmountSettleEpsilon));
    if (alreadySettled && std::abs(m_amount.value - target) < kAmountSettleEpsilon)
    {
        m_amount.value = target;
        m_amount.target = target;
        m_amount.velocity = 0.0;
        return;
    }

    m_amount.target = target;
    startTicking();
}

qreal MagnifyAnimator::cursor() const
{
    return m_cursor.value;
}

qreal MagnifyAnimator::amount() const
{
    return m_amount.value;
}

void MagnifyAnimator::snapTo(qreal cursor, qreal amount)
{
    m_cursor.target = std::isfinite(cursor) ? cursor : 0.0;
    m_cursor.value = m_cursor.target;
    m_cursor.velocity = 0.0;

    m_amount.target = clampAmount(amount);
    m_amount.value = m_amount.target;
    m_amount.velocity = 0.0;

    stopTicking();
}

void MagnifyAnimator::setActive(bool active)
{
    m_active = active;
    if (!active)
    {
        stopTicking();
        return;
    }
    if (!settled())
    {
        startTicking();
    }
}

#ifdef MYDOCK_TESTING
bool MagnifyAnimator::tickingForTesting() const
{
    return m_timer.isActive();
}

qint32 MagnifyAnimator::tickIntervalForTesting() const
{
    return m_timer.interval();
}

void MagnifyAnimator::advanceForTesting(qreal dtSeconds, qsizetype steps)
{
    for (qsizetype step = 0; step < steps; ++step)
    {
        advance(dtSeconds);
    }
}

qreal MagnifyAnimator::cursorSettleVelocityForTesting() const
{
    return settleVelocityEpsilon(kCursorSettleEpsilon);
}

bool MagnifyAnimator::settledForTesting() const
{
    return settled();
}

void MagnifyAnimator::setSpringConfigForTesting(const dock::SpringConfig& config)
{
    m_config = config;
}
#endif

void MagnifyAnimator::tick()
{
    // dt 取真实流逝时间：卡顿、断点或系统休眠之后不会按「假设 5ms」把动画跳过去
    qreal dtSeconds = kTickSeconds;
    if (m_clock.isValid())
    {
        const qint64 elapsedNs = m_clock.nsecsElapsed();
        m_clock.restart();
        const qreal elapsed = static_cast<qreal>(elapsedNs) / 1.0e9;
        if (elapsed > 0.0 && std::isfinite(elapsed))
        {
            dtSeconds = elapsed;
        }
    }
    advance(dtSeconds);
}

void MagnifyAnimator::advance(qreal dtSeconds)
{
    const qreal cursorBefore = m_cursor.value;
    const qreal amountBefore = m_amount.value;

    dock::springAdvance(m_cursor, m_config, dtSeconds);
    dock::springAdvance(m_amount, m_config, dtSeconds);

    if (settled())
    {
        // 收尾这一帧直接落到目标值：浮点残差会让宿主在末尾几帧里反复重排 0.1px，
        // 也让「已收敛」和「还差一点」两个状态互相打架
        dock::springSnap(m_cursor);
        dock::springSnap(m_amount);
        stopTicking();
    }

    if (m_cursor.value != cursorBefore || m_amount.value != amountBefore)
    {
        emit updated();
    }
}

bool MagnifyAnimator::settled() const
{
    // 两根弹簧的容差各自按自身值域给：光标是像素，强度是 0..1
    return dock::springSettled(m_cursor, kCursorSettleEpsilon,
                               settleVelocityEpsilon(kCursorSettleEpsilon)) &&
           dock::springSettled(m_amount, kAmountSettleEpsilon,
                               settleVelocityEpsilon(kAmountSettleEpsilon));
}

void MagnifyAnimator::startTicking()
{
    if (!m_active || m_timer.isActive())
    {
        return;
    }
    m_clock.start();
    m_timer.start();
}

void MagnifyAnimator::stopTicking()
{
    m_timer.stop();
    m_clock.invalidate();
}
}  // namespace my_dock::ui
