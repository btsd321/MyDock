/**
 * @file   FrameTimingProbe.hpp
 * @brief  帧计时探针：把 DockWindow 里的埋点逻辑与缓冲/输出职责独立出来。
 *
 * @details
 * `paintEvent` 里只调用 `beginFrame()` / `endFrame()`，探针内部完成：
 * - 判定 `mydock.paint` 调试日志是否开启（关闭时只多一次布尔判断，不读时钟）；
 * - 把「本帧绘制耗时 + 与上一帧的间隔」写入预分配缓冲，绘制路径内零分配、零 IO；
 * - 由内部定时器每秒批量输出一次，缓冲写满时丢弃并且只记丢弃计数。
 *
 * 输出格式与 `scripts/metrics.ps1` 的解析契约一致（`frame cost_us=… interval_us=…`），
 * 改动格式会让帧率验收脚本失效。
 *
 * @note 探针是独立 QObject：由 `DockWindow` 按值持有，生命周期与窗口一致；
 *       析构时停止定时器并补齐最后一批样本，避免验收脚本少统计尾部数据。
 */
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <array>

namespace my_dock::ui
{
/**
 * @brief 单帧计时采样。
 */
struct FrameSample
{
    qint64 costUs{0};       ///< 本帧绘制耗时（微秒）
    qint64 intervalUs{-1};  ///< 与上一帧开始时刻的间隔（微秒），-1 表示首帧或未写入
};

/**
 * @brief 帧计时探针：见文件头说明。
 */
class FrameTimingProbe : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造探针并启动批量输出定时器。
     * @note 不提供 parent 参数：本类约定为持有者的按值成员，若挂到 QObject 父对象上，
     *       父对象析构时会 delete 成员内存，造成双重释放。
     */
    FrameTimingProbe();

    /**
     * @brief 析构探针：停止定时器并输出最后一批样本。
     */
    ~FrameTimingProbe() override;

    /**
     * @brief 标记一帧开始；未开启调试日志时不读时钟。
     * @note 只用于计时，不影响绘制：嵌套调用（例如 paintEvent 内触发 render()）
     *       只统计最外层一帧，避免内层覆盖起始时刻导致外层样本丢失。
     */
    void beginFrame();

    /**
     * @brief 标记一帧结束：计算耗时与间隔并写入缓冲。
     * @note 必须在 `beginFrame()` 之后、同一线程调用；未计时时安全忽略。
     */
    void endFrame();

    /**
     * @brief 立即输出缓冲中的样本并清空。
     * @note 只由定时器与析构调用，不要在绘制路径里调用。
     */
    void flush();

private:
    /// 帧采样缓冲容量：约 200fps 下 10 秒，远大于 1 秒的输出周期，高帧率不溢出。
    static constexpr qsizetype kSampleCapacity = 2048;
    /// 采样批量输出周期（毫秒）。
    static constexpr qint32 kFlushIntervalMs = 1000;

    QElapsedTimer m_clock;                                 ///< 单调时钟，纳秒精度
    qint64 m_frameStartNs{-1};                             ///< 本帧开始时刻；-1 表示未计时
    qint32 m_depth{0};                                     ///< beginFrame 嵌套深度
    qint64 m_lastFrameStartNs{-1};                         ///< 上一帧开始时刻，用于算间隔
    std::array<FrameSample, kSampleCapacity> m_samples{};  ///< 预分配采样缓冲
    qsizetype m_sampleCount{0};                            ///< 缓冲中已写入的采样数
    qsizetype m_droppedSamples{0};                         ///< 缓冲写满后丢弃的采样数
    QTimer m_flushTimer;                                   ///< 批量输出定时器
};
}  // namespace my_dock::ui
