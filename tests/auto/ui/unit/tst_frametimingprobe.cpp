/**
 * @file   tst_frametimingprobe.cpp
 * @brief  帧计时探针用例：锁定日志格式（scripts/metrics.ps1 的解析契约）。
 *
 * @details 验收脚本按 `frame cost_us=<n> interval_us=<n>` 与
 *          `frame dropped_samples=<n>` 两行正则解析，改动这两个字符串会让帧率
 *          验收静默失效，所以这里用消息处理器捕获实际输出逐条断言。
 */
#include <QRegularExpression>
#include <QStringList>

#include <QtTest/QtTest>

#include "ui/common/FrameTimingProbe.hpp"

namespace
{
/// 捕获到的日志行（只保留非空行）。
QStringList g_captured;

/**
 * @brief 测试用消息处理器：把日志消息按行存进 g_captured。
 * @param type 消息级别（未使用）。
 * @param context 消息上下文（未使用）。
 * @param message 消息正文。
 */
void captureHandler(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    Q_UNUSED(type)
    Q_UNUSED(context)
    g_captured.append(message);
}
}  // namespace

/**
 * @brief 帧计时探针用例。
 */
class FrameTimingProbeTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 打开 mydock.paint 调试日志并安装捕获器。
     */
    void initTestCase();

    /**
     * @brief 恢复日志规则与消息处理器。
     */
    void cleanupTestCase();

    /**
     * @brief 每例开始清空捕获，避免互相污染。
     */
    void init();

    /**
     * @brief 单帧输出必须匹配 metrics.ps1 解析契约，首帧 interval 为 -1。
     */
    void singleFrame_matchesMetricsContract();

    /**
     * @brief 连续两帧：第二帧的 interval 必须非负。
     */
    void secondFrame_hasNonNegativeInterval();

    /**
     * @brief 嵌套帧只统计最外层一帧，避免内层覆盖起始时刻。
     */
    void nestedFrames_onlyCountOutermost();

    /**
     * @brief 缓冲写满后丢弃并上报 dropped_samples。
     */
    void droppedSamples_areReported();
};

void FrameTimingProbeTest::initTestCase()
{
    QLoggingCategory::setFilterRules(QStringLiteral("mydock.paint.debug=true"));
    qInstallMessageHandler(captureHandler);
}

void FrameTimingProbeTest::cleanupTestCase()
{
    qInstallMessageHandler(nullptr);
    QLoggingCategory::setFilterRules(QString());
}

void FrameTimingProbeTest::init()
{
    g_captured.clear();
}

void FrameTimingProbeTest::singleFrame_matchesMetricsContract()
{
    my_dock::ui::FrameTimingProbe probe;
    probe.beginFrame();
    probe.endFrame();
    probe.flush();

    // 只统计探针自己的输出：进程里其他 Qt 日志也可能进捕获器
    QStringList frames;
    for (const QString& line : g_captured)
    {
        if (line.startsWith(QStringLiteral("frame ")))
        {
            frames.append(line);
        }
    }
    QCOMPARE(frames.size(), 1);
    const QRegularExpression pattern(QStringLiteral("^frame cost_us=(\\d+) interval_us=(-1)$"));
    QVERIFY2(pattern.match(frames.first()).hasMatch(), qPrintable(frames.first()));
}

void FrameTimingProbeTest::secondFrame_hasNonNegativeInterval()
{
    my_dock::ui::FrameTimingProbe probe;
    probe.beginFrame();
    probe.endFrame();
    probe.beginFrame();
    probe.endFrame();
    probe.flush();

    QStringList frames;
    for (const QString& line : g_captured)
    {
        if (line.startsWith(QStringLiteral("frame ")))
        {
            frames.append(line);
        }
    }
    QCOMPARE(frames.size(), 2);
    const QRegularExpression pattern(QStringLiteral("^frame cost_us=\\d+ interval_us=(\\d+)$"));
    QVERIFY2(pattern.match(frames.at(1)).hasMatch(), qPrintable(frames.at(1)));
}

void FrameTimingProbeTest::nestedFrames_onlyCountOutermost()
{
    my_dock::ui::FrameTimingProbe probe;
    probe.beginFrame();
    probe.beginFrame();
    probe.endFrame();
    probe.endFrame();
    probe.flush();

    qint32 sampleLines = 0;
    for (const QString& line : g_captured)
    {
        if (line.startsWith(QStringLiteral("frame cost_us=")))
        {
            ++sampleLines;
        }
    }
    QCOMPARE(sampleLines, 1);
}

void FrameTimingProbeTest::droppedSamples_areReported()
{
    // 缓冲容量 2048：写 2050 帧后应丢弃 2 帧并在 flush 时单独上报
    my_dock::ui::FrameTimingProbe probe;
    constexpr qint32 kFrames = 2050;
    for (qint32 index = 0; index < kFrames; ++index)
    {
        probe.beginFrame();
        probe.endFrame();
    }
    probe.flush();

    qint32 sampleLines = 0;
    bool droppedReported = false;
    for (const QString& line : g_captured)
    {
        if (line.startsWith(QStringLiteral("frame cost_us=")))
        {
            ++sampleLines;
        }
        if (line == QStringLiteral("frame dropped_samples=2"))
        {
            droppedReported = true;
        }
    }
    QCOMPARE(sampleLines, 2048);
    QVERIFY(droppedReported);
}

QTEST_GUILESS_MAIN(FrameTimingProbeTest)

#include "tst_frametimingprobe.moc"
