/**
 * @file   SpectrumWidget.cpp
 * @brief  频谱小部件的实现：柱状几何与静音判定（纯函数）+ 环形缓冲 + 33 ms 刷新。
 *
 * @details
 * 数据流：
 * 采集线程 `appendFrames()` → 加锁环形缓冲（`m_ring`）→
 * GUI 线程定时器 `processPendingSamples()` 取最新 ≤1024 点 → `SpectrumAnalyzer::process()` →
 * `computeSpectrumBars()` 算好矩形缓存 → `paintContent()` 只 `fillRect`。
 *
 * 停刷与恢复共用同一套判据（`kSpectrumSilenceLevel` 作用在归一化频段幅度上）：
 * - 停：所有频段低于阈值且 2 秒没有「有声音」的帧，或 2 秒没有收到任何帧（设备消失）；
 * - 恢复：250 ms 维护定时器把环形缓冲里的新数据也过一遍 FFT，任一频段达到阈值才重新
 *   拉起 33 ms 定时器。恢复与停止用同一把尺子，低音量素材不会在两秒边界上反复闪烁。
 *
 * @note
 * - 回调线程里没有分配、没有 Qt 事件、没有 QWidget：只有环形写入与一个帧时间戳。
 *   这是「宿主 stop 会阻塞等待」前提下唯一安全的做法。
 * - 33 ms 定时器停掉之后维护定时器仍在跑（250 ms 一次）：采样率复查与恢复探测都在那里，
 *   静音时最多每秒 4 次 FFT（约 20 万次浮点运算/秒），代价可以忽略。
 *
 * @warning 不要在 `paintContent()` 里重算柱状几何：柱高依赖频段幅度，
 *          必须在数据更新时（定时器里）算好。
 */
#include <QColor>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QRect>
#include <QResizeEvent>
#include <QShowEvent>
#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <QtMath>
#include <cmath>
#include <utility>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/items/SpectrumWidget.hpp"

namespace my_dock::widgets
{
namespace
{
/// 皮肤没有配文字色时的兜底柱体色（深色皮肤上的浅灰）。
inline QColor fallbackBarColor()
{
    return QColor(0xE0, 0xE0, 0xE0);
}
}  // namespace

QList<QRect> computeSpectrumBars(const QRect& area, const QList<qreal>& levels, qint32 gapPx)
{
    QList<QRect> bars;
    if (levels.isEmpty() || area.width() <= 0 || area.height() <= 0)
    {
        return bars;
    }

    const qint32 count = static_cast<qint32>(levels.size());
    const qint32 slot = area.width() / count;
    if (slot <= 0)
    {
        // 区域窄到每根柱子不足 1 px：整排不画，避免画成互相重叠的噪点
        return bars;
    }
    // 间隙不能吃掉整根柱子：槽宽 ≤ 1 px 时间隙退化为 0
    const qint32 gap = qBound<qint32>(0, gapPx, slot - 1);
    const qint32 barWidth = slot - gap;

    bars.reserve(count);
    for (qint32 index = 0; index < count; ++index)
    {
        const qreal level = qBound(0.0, levels.at(static_cast<qsizetype>(index)), 1.0);
        const qint32 height = qRound(level * static_cast<qreal>(area.height()));
        const qint32 x = area.left() + slot * index;
        if (height <= 0)
        {
            // 幅度为 0：返回空矩形，绘制时直接跳过（不用特判）
            bars.append(QRect(x, area.bottom() + 1, barWidth, 0));
            continue;
        }
        bars.append(QRect(x, area.bottom() - height + 1, barWidth, height));
    }
    return bars;
}

bool isSpectrumSilent(const QList<qreal>& levels, qreal silenceLevel)
{
    if (levels.isEmpty())
    {
        return true;
    }
    for (const qreal level : levels)
    {
        if (level >= silenceLevel)
        {
            return false;
        }
    }
    return true;
}

bool shouldStopSpectrumRefresh(qint64 nowMs, qint64 lastSoundMs, qint64 lastFrameMs,
                               const QList<qreal>& levels, qreal silenceLevel, qint64 holdMs)
{
    // 采集侧断流（设备被拔掉、音频服务重启）：没有新帧，频谱只能画空
    if (nowMs - lastFrameMs > holdMs)
    {
        return true;
    }
    if (!isSpectrumSilent(levels, silenceLevel))
    {
        return false;
    }
    // 契约 §7：静音满 2 秒停刷
    return (nowMs - lastSoundMs) > holdMs;
}

SpectrumWidget::SpectrumWidget(WidgetContext* context) : WidgetWindow(nullptr)
{
    m_clock.start();
    if (context != nullptr)
    {
        setContext(context);
    }
    setWidgetType(WidgetType::Spectrum);
    // 分析器初始输出是全 0 的 bands 段：先取一份，首帧之前柱状几何也是「N 根空柱」
    m_levels = m_analyzer.levels();
    // setContext() 期间用的是基类初值（Clock）的几何，这里按 Spectrum 尺寸重建一次缓存
    rebuildBarRects();
}

SpectrumWidget::~SpectrumWidget()
{
    // 回调捕获了 this：析构前必须停采集与定时器（context 生命周期长于窗口）
    releaseResources();
}

WidgetWindow* SpectrumWidget::create(WidgetContext* context)
{
    return new SpectrumWidget(context);
}

#ifdef MYDOCK_TESTING
QList<QRect> SpectrumWidget::barsForTesting() const
{
    return m_barRects;
}

bool SpectrumWidget::frameTimerActiveForTesting() const
{
    return m_frameTimerId != 0;
}

QList<qreal> SpectrumWidget::levelsForTesting() const
{
    return m_levels;
}

void SpectrumWidget::feedFramesForTesting(const float* samples, qsizetype count)
{
    appendFrames(samples, count);
}

void SpectrumWidget::frameTickForTesting()
{
    onFrameTick();
}

void SpectrumWidget::maintenanceTickForTesting()
{
    onMaintenanceTick();
}

void SpectrumWidget::stopFrameTimerForTesting()
{
    stopFrameTimer();
}

void SpectrumWidget::stopCaptureForTesting()
{
    m_loopback.stop();
}
#endif

void SpectrumWidget::applySettings(const QJsonObject& settings)
{
    m_settings = SpectrumSettings::fromJson(settings);
    // 频段数变化会重建频段边界并清零平滑状态（见 SpectrumAnalyzer.hpp）
    m_analyzer.setBands(m_settings.bands);
    m_levels = m_analyzer.levels();

    if (m_disposed || context() == nullptr)
    {
        rebuildBarRects();
        return;
    }

    if (m_maintenanceTimerId == 0)
    {
        m_maintenanceTimerId = context()->setInterval(kSpectrumMaintenanceIntervalMs,
                                                      [this]()
                                                      {
                                                          onMaintenanceTick();
                                                      });
    }
    if (m_frameTimerId == 0 && m_maintenanceTimerId != 0)
    {
        // 首次进入：先把 33 ms 定时器挂上（有无声音都在跑，静音满 2 秒后才停），
        // 再启动采集；采集失败时定时器会按静音规则自行停下
        startFrameTimer();
        maybeStartCapture();
    }
    rebuildBarRects();
}

void SpectrumWidget::onSkinChanged(const render::SkinSpec& skin)
{
    Q_UNUSED(skin)
    // 基类已按皮肤透明度折算过 textColor()，柱体色与文字色同源；
    // 兜底色也必须过 blendedColor()，否则调低透明度时柱子仍是实心的
    const QColor text = textColor();
    m_barColor = text.isValid() ? text : blendedColor(fallbackBarColor());
}

void SpectrumWidget::onDispose()
{
    if (m_disposed)
    {
        return;
    }
    m_disposed = true;
    releaseResources();
    // 卸载后画空：清掉残留柱高，避免窗口还活着的一瞬间显示最后一帧
    m_analyzer.reset();
    m_levels = QList<qreal>(m_analyzer.bands(), 0.0);
    rebuildBarRects();
    update();
}

void SpectrumWidget::releaseResources()
{
    stopFrameTimer();
    if (m_maintenanceTimerId != 0 && context() != nullptr)
    {
        context()->clearTimer(m_maintenanceTimerId);
    }
    m_maintenanceTimerId = 0;
    // 返回后保证不再收到回调（见 AudioLoopback.hpp 的 stop() 契约）
    m_loopback.stop();
}

void SpectrumWidget::maybeStartCapture()
{
    if (m_disposed || context() == nullptr || m_loopback.isActive())
    {
        return;
    }
    const qint64 now = m_clock.elapsed();
    if (now - m_lastStartAttemptMs < kSpectrumStartRetryIntervalMs)
    {
        return;
    }
    // 时间戳必须在阻塞调用之前写入：start() 最多阻塞 2 秒，
    // 若等它返回再取时间，节流窗口会被调用耗时吃掉，两次尝试会挤在一起
    m_lastStartAttemptMs = now;
    startCapture();
}

void SpectrumWidget::startCapture()
{
    QString error;
    const bool started = m_loopback.start(
        [this](const float* samples, qsizetype count)
        {
            appendFrames(samples, count);
        },
        &error);
    if (!started)
    {
        // 没有可用设备是正常情况：画空、不报错，日志每秒最多一条
        logDebug(error.isEmpty() ? QStringLiteral("音频回环采集不可用，频谱保持空态")
                                 : QStringLiteral("音频回环采集不可用：%1").arg(error));
        return;
    }

    // 频段边界依赖真实混音采样率：启动成功后立刻对齐一次，之后由维护定时器复查
    const qreal rate = m_loopback.sampleRate();
    if (rate > 0.0)
    {
        m_analyzer.setSampleRate(rate);
    }
}

void SpectrumWidget::appendFrames(const float* samples, qsizetype count)
{
    if (samples == nullptr || count <= 0)
    {
        return;
    }

    // 只有环形写入与一个时间戳：没有分配、没有 Qt 事件、没有 QWidget（采集线程）
    QMutexLocker locker(&m_ringMutex);
    for (qsizetype index = 0; index < count; ++index)
    {
        const float value = samples[index];
        if (!qIsFinite(value))
        {
            // 采集侧可能送来 NaN / Inf：丢弃且不计入长度，避免污染后续 FFT
            continue;
        }
        m_ring[m_ringWrite] = value;
        m_ringWrite = (m_ringWrite + 1) % static_cast<qsizetype>(kSpectrumRingCapacity);
        m_ringFilled =
            qMin<qsizetype>(m_ringFilled + 1, static_cast<qsizetype>(kSpectrumRingCapacity));
        m_ringTotalSamples += 1;
    }
    m_lastFrameMs = m_clock.elapsed();
}

qsizetype SpectrumWidget::takeLatestSamples(float* destination, qsizetype capacity)
{
    if (destination == nullptr || capacity <= 0)
    {
        return 0;
    }
    constexpr qsizetype kCapacity = static_cast<qsizetype>(kSpectrumRingCapacity);

    QMutexLocker locker(&m_ringMutex);
    const qsizetype available = qMin<qsizetype>(m_ringFilled, capacity);
    if (available <= 0)
    {
        return 0;
    }
    // 环形缓冲里最新的 available 个点：从写入位置往前数 available 个
    const qsizetype start = (m_ringWrite - available + kCapacity) % kCapacity;
    for (qsizetype index = 0; index < available; ++index)
    {
        destination[index] = m_ring[(start + index) % kCapacity];
    }
    return available;
}

bool SpectrumWidget::processPendingSamples(qint64 nowMs)
{
    qint64 totalSamples = 0;
    {
        QMutexLocker locker(&m_ringMutex);
        totalSamples = m_ringTotalSamples;
    }
    if (totalSamples == m_lastProcessedSamples)
    {
        return false;
    }
    m_lastProcessedSamples = totalSamples;

    const qsizetype available = takeLatestSamples(m_scratch.data(), kSpectrumFftSize);
    if (available <= 0)
    {
        return false;
    }
    m_levels = m_analyzer.process(m_scratch.data(), available);
    if (!isSpectrumSilent(m_levels, kSpectrumSilenceLevel))
    {
        m_lastSoundMs = nowMs;
    }
    rebuildBarRects();
    return true;
}

void SpectrumWidget::startFrameTimer()
{
    if (m_frameTimerId != 0 || m_disposed || context() == nullptr)
    {
        return;
    }
    // 恢复刷新前清掉上一轮累积的窗口样本与平滑状态：旧窗口会让恢复后的第一帧失真
    m_analyzer.reset();
    // 恢复时重新给满一个静音窗口，避免「刚恢复就立刻判静音又停掉」
    m_lastSoundMs = m_clock.elapsed();
    // 强制下一次 tick 处理缓冲里已有的数据（可能正是把定时器唤醒的那一段）
    m_lastProcessedSamples = -1;
    m_frameTimerId = context()->setInterval(kSpectrumFrameIntervalMs,
                                            [this]()
                                            {
                                                onFrameTick();
                                            });
}

void SpectrumWidget::stopFrameTimer()
{
    if (m_frameTimerId != 0 && context() != nullptr)
    {
        context()->clearTimer(m_frameTimerId);
    }
    m_frameTimerId = 0;
}

void SpectrumWidget::onFrameTick()
{
    if (m_disposed)
    {
        return;
    }
    const qint64 now = m_clock.elapsed();
    if (processPendingSamples(now))
    {
        update();
    }

    qint64 lastFrameMs = 0;
    {
        QMutexLocker locker(&m_ringMutex);
        lastFrameMs = m_lastFrameMs;
    }

    if (shouldStopSpectrumRefresh(now, m_lastSoundMs, lastFrameMs, m_levels, kSpectrumSilenceLevel,
                                  kSpectrumSilenceHoldMs))
    {
        // 停刷：注销 33 ms 定时器（句柄清零），恢复由维护定时器负责
        stopFrameTimer();
        m_analyzer.reset();
        m_levels = QList<qreal>(m_analyzer.bands(), 0.0);
        rebuildBarRects();
        update();
    }
}

void SpectrumWidget::onMaintenanceTick()
{
    if (m_disposed)
    {
        return;
    }
    const qint64 now = m_clock.elapsed();

    // 1) 采样率复查：设备切换后混音采样率可能从 48 kHz 变成 44.1 kHz（契约 §7）
    const qreal rate = m_loopback.sampleRate();
    if (rate > 0.0 && !qFuzzyCompare(rate, m_analyzer.sampleRate()))
    {
        m_analyzer.setSampleRate(rate);
    }

    // 2) 采集没起来：按节流窗口重试（设备后插上时能自己恢复）。
    //    不在此处 return：缓冲里可能已经有上次采集留下的新数据，恢复判定照样要看一眼
    if (!m_loopback.isActive())
    {
        maybeStartCapture();
    }

    // 3) 静音停刷后的恢复：用与停刷完全相同的判据（归一化频段幅度）
    if (m_frameTimerId != 0)
    {
        return;
    }
    if (!processPendingSamples(now))
    {
        return;
    }
    if (!isSpectrumSilent(m_levels, kSpectrumSilenceLevel))
    {
        startFrameTimer();
        update();
        return;
    }
    // 仍然是静音：把探测用的这一窗丢掉，屏上保持空态
    m_analyzer.reset();
    m_levels = QList<qreal>(m_analyzer.bands(), 0.0);
    rebuildBarRects();
}

void SpectrumWidget::rebuildBarRects()
{
    m_barRects = computeSpectrumBars(contentRect(), m_levels, kSpectrumBarGapPx);
}

void SpectrumWidget::logDebug(const QString& message)
{
    if (context() == nullptr)
    {
        return;
    }
    const qint64 now = m_clock.elapsed();
    if (now - m_lastLogMs < kSpectrumLogIntervalMs)
    {
        return;
    }
    m_lastLogMs = now;
    context()->log(WidgetLogLevel::Debug, QStringView(message));
}

void SpectrumWidget::paintContent(QPainter& painter, const QRect& contentRect)
{
    // 柱状几何在数据更新时算好：这里只做 fillRect，没有计算、没有分配
    Q_UNUSED(contentRect)
    if (m_barRects.isEmpty() || !m_barColor.isValid())
    {
        return;
    }
    for (const QRect& bar : std::as_const(m_barRects))
    {
        if (!bar.isEmpty())
        {
            painter.fillRect(bar, m_barColor);
        }
    }
}

void SpectrumWidget::resizeEvent(QResizeEvent* event)
{
    WidgetWindow::resizeEvent(event);
    rebuildBarRects();
}

void SpectrumWidget::showEvent(QShowEvent* event)
{
    WidgetWindow::showEvent(event);
    rebuildBarRects();
}

namespace
{
/**
 * @brief 把本小部件登记进内置注册表（契约 §10.4）。
 * @note 注册发生在静态初始化期，只存描述与函数指针，不碰 QWidget 与音频设备。
 */
const ::my_dock::widgets::WidgetRegistrar s_registrar(
    ::my_dock::widgets::WidgetDescriptor{WidgetType::Spectrum, false, QSize()},
    &SpectrumWidget::create);
}  // namespace
}  // namespace my_dock::widgets
