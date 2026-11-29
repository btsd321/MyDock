/**
 * @file   FrameTimingProbe.cpp
 * @brief  帧计时探针实现：采样写入与批量日志输出。
 *
 * @details 输出格式是 `scripts/metrics.ps1` 的解析契约，改动前先确认脚本正则：
 * `frame cost_us=<n> interval_us=<n>` 与 `frame dropped_samples=<n>`。
 */
#include <QLoggingCategory>
#include <QString>

#include "ui/common/FrameTimingProbe.hpp"

namespace
{
// 帧计时日志：调试级默认关闭，QT_LOGGING_RULES="mydock.paint.debug=true" 开启，
// 由 scripts/metrics.ps1 解析；关闭时 paintEvent 只多一次布尔判断。
// 第三参数 QtInfoMsg 只影响类别默认级别，不影响 .debug 开关。
Q_LOGGING_CATEGORY(lcPaint, "mydock.paint", QtInfoMsg)
}  // namespace

namespace my_dock::ui
{
FrameTimingProbe::FrameTimingProbe()
{
    m_clock.start();
    // 每秒批量输出一次：输出发生在两帧之间，最多影响每秒一个间隔样本。
    // 定时器无条件运行：日志开关可能在构造后才打开，空缓冲时 flush 只是一次比较
    m_flushTimer.setInterval(kFlushIntervalMs);
    connect(&m_flushTimer, &QTimer::timeout, this, &FrameTimingProbe::flush);
    m_flushTimer.start();
}

FrameTimingProbe::~FrameTimingProbe()
{
    m_flushTimer.stop();
    // 退出前补齐最后一批采样，避免 metrics.ps1 少统计尾部数据
    flush();
}

void FrameTimingProbe::beginFrame()
{
    if (!lcPaint().isDebugEnabled())
    {
        // 只在没有外层帧时清起始时刻：外层正在计时、中途关掉日志时不能把它抹掉
        if (m_depth == 0)
        {
            m_frameStartNs = -1;
        }
        return;
    }
    // 嵌套重绘（paintEvent 内的 render() 等）只统计最外层：内层不再覆盖起始时刻
    if (m_depth++ > 0)
    {
        return;
    }
    m_frameStartNs = m_clock.nsecsElapsed();
}

void FrameTimingProbe::endFrame()
{
    if (m_depth == 0)
    {
        return;
    }
    --m_depth;
    if (m_depth > 0 || m_frameStartNs < 0)
    {
        return;
    }

    // cost：本次绘制（含 QPainter 析构）的 CPU 耗时，不含分层窗口合成与上屏
    // interval：与上一帧开始时刻的间隔，-1 表示首帧；空闲间隙由脚本按阈值剔除
    const qint64 costUs = (m_clock.nsecsElapsed() - m_frameStartNs) / 1000;
    const qint64 intervalUs =
        m_lastFrameStartNs < 0 ? -1 : (m_frameStartNs - m_lastFrameStartNs) / 1000;
    m_lastFrameStartNs = m_frameStartNs;
    m_frameStartNs = -1;

    // 只写预分配缓冲：绘制路径内不分配、不做 IO；写满时丢弃并只记计数
    if (m_sampleCount < static_cast<qsizetype>(m_samples.size()))
    {
        m_samples[static_cast<std::size_t>(m_sampleCount)] = {costUs, intervalUs};
        ++m_sampleCount;
    }
    else
    {
        ++m_droppedSamples;
    }
}

void FrameTimingProbe::flush()
{
    // 一个输出周期内没有任何帧：下一帧与上一帧之间是空闲或计时刚开启，间隔没有意义，
    // 重置基准让下一帧按首帧（interval=-1）记录
    if (m_sampleCount == 0)
    {
        // 没有任何采样：重置间隔基准；同时把嵌套深度归零。
        // flush 只会在两帧之间运行，若此刻 depth 仍不为 0，说明某次 beginFrame 之后
        // 提前返回（没有配对的 endFrame），不复位会让探针从此永久停止采样
        m_lastFrameStartNs = -1;
        m_frameStartNs = -1;
        m_depth = 0;
    }
    for (qsizetype index = 0; index < m_sampleCount; ++index)
    {
        const FrameSample& sample = m_samples[static_cast<std::size_t>(index)];
        qCDebug(lcPaint).noquote() << QStringLiteral("frame cost_us=%1 interval_us=%2")
                                          .arg(sample.costUs)
                                          .arg(sample.intervalUs);
    }
    m_sampleCount = 0;
    if (m_droppedSamples > 0)
    {
        qCDebug(lcPaint).noquote()
            << QStringLiteral("frame dropped_samples=%1").arg(m_droppedSamples);
        m_droppedSamples = 0;
    }
}
}  // namespace my_dock::ui
