/**
 * @file   RestartPolicy.hpp
 * @brief  辅助进程的重启策略：退避档位与崩溃预算。
 *
 * @details
 * 与套接字、进程都无关：只看它就能推理「这次失败之后该等多久、还该不该继续重启」。
 * 默认值是生产参数：退避 1、1、2、4、8、16 秒封顶；10 分钟窗口内崩溃超过 5 次（即第 6 次）
 * 即停止重启。
 *
 * @note 时间戳由调用方传入毫秒值（`QDateTime::currentMSecsSinceEpoch()`），策略本身
 *       不读时钟，行为因此可复现。
 */

#pragma once

#include <QList>
#include <QtGlobal>

namespace my_dock::ipc
{
/// 退避起始间隔（毫秒）：1 秒起步。
inline constexpr qint32 kDefaultBackoffBaseMs = 1000;

/// 退避上限（毫秒）：16 秒封顶。
inline constexpr qint32 kDefaultBackoffMaxMs = 16000;

/// 崩溃预算窗口（毫秒）：10 分钟。
inline constexpr qint32 kDefaultCrashBudgetWindowMs = 10 * 60 * 1000;

/// 崩溃预算次数：窗口内崩溃**超过**这个次数即停止重启。
inline constexpr qint32 kDefaultCrashBudgetCount = 5;

/**
 * @brief 重启策略：退避档位与崩溃预算。
 */
class RestartPolicy final
{
public:
    /**
     * @brief 用默认值构造。
     * @note 默认值即生产参数；用例通过 `configure()` 换成毫秒级小值。
     */
    RestartPolicy() = default;

    /**
     * @brief 设置参数并清零记录。
     * @param backoffBaseMs 退避起始间隔（毫秒）。
     * @param backoffMaxMs 退避上限（毫秒）。
     * @param budgetWindowMs 崩溃预算窗口（毫秒）。
     * @param budgetCount 窗口内允许的崩溃次数（超过即停止重启）。
     */
    void configure(qint32 backoffBaseMs, qint32 backoffMaxMs, qint32 budgetWindowMs,
                   qint32 budgetCount)
    {
        m_backoffBaseMs = qMax<qint32>(1, backoffBaseMs);
        m_backoffMaxMs = qMax(m_backoffBaseMs, backoffMaxMs);
        m_budgetWindowMs = qMax<qint32>(1, budgetWindowMs);
        m_budgetCount = qMax<qint32>(0, budgetCount);
        reset();
    }

    /**
     * @brief 记录一次崩溃。
     * @param nowMs 当前毫秒时间戳。
     */
    void recordCrash(qint64 nowMs)
    {
        m_crashTimes.append(nowMs);
        prune(nowMs);
    }

    /**
     * @brief 判断预算是否耗尽。
     * @return 窗口内崩溃次数**超过** `budgetCount` 返回 true。
     * @note 用「超过」而不是「达到」：约定是「10 分钟内崩溃超过 5 次」（第 6 次）。
     */
    bool budgetExhausted() const
    {
        return m_crashTimes.size() > static_cast<qsizetype>(m_budgetCount);
    }

    /**
     * @brief 计算下一次重启的退避毫秒数。
     * @return `backoffBaseMs × 2^(连续失败次数-1)`，封顶 `backoffMaxMs`。
     * @note 连续失败次数从 0 起步并钳到至少 1 档，因此默认参数下依次为 1、1、2、4、8、16 秒，
     *       封顶后不再增长。
     */
    qint32 nextBackoffMs()
    {
        qint64 delay = m_backoffBaseMs;
        const qint32 steps = qBound<qint32>(1, m_consecutiveFailures, 8);
        for (qint32 index = 1; index < steps && delay < m_backoffMaxMs; ++index)
        {
            delay *= 2;
        }
        m_consecutiveFailures += 1;
        return static_cast<qint32>(qMin<qint64>(delay, m_backoffMaxMs));
    }

    /// @brief 清零全部记录与退避档位（configure 与「预算耗尽后重新开始」时用）。
    void reset()
    {
        m_crashTimes.clear();
        m_consecutiveFailures = 0;
    }

    /// @brief 只把退避档位清零（子进程恢复可用后调用），崩溃预算窗口保持不变。
    void resetBackoff()
    {
        m_consecutiveFailures = 0;
    }

    /// @brief 窗口内的崩溃次数。
    qsizetype crashCount() const
    {
        return m_crashTimes.size();
    }

private:
    /**
     * @brief 丢掉窗口外的崩溃记录。
     * @param nowMs 当前毫秒时间戳。
     */
    void prune(qint64 nowMs) const
    {
        const qint64 oldest = nowMs - m_budgetWindowMs;
        while (!m_crashTimes.isEmpty() && m_crashTimes.first() < oldest)
        {
            m_crashTimes.removeFirst();
        }
    }

    mutable QList<qint64> m_crashTimes;                    ///< 崩溃时间戳（毫秒）
    qint32 m_backoffBaseMs{kDefaultBackoffBaseMs};         ///< 退避起始间隔
    qint32 m_backoffMaxMs{kDefaultBackoffMaxMs};           ///< 退避上限
    qint32 m_budgetWindowMs{kDefaultCrashBudgetWindowMs};  ///< 预算窗口
    qint32 m_budgetCount{kDefaultCrashBudgetCount};        ///< 预算次数
    qint32 m_consecutiveFailures{0};                       ///< 连续失败次数（决定退避档位）
};
}  // namespace my_dock::ipc
