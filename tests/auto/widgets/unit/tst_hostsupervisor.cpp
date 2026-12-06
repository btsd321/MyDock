/**
 * @file   tst_hostsupervisor.cpp
 * @brief  小部件宿主监督者（dock 侧）的进程级用例：握手、心跳、退避重启与关闭。
 *
 * @details
 * 用例驱动的是**真实进程**：`tests/auto/widgets/unit/fakes/FakeWidgetHost` 是一个独立可执行
 * 文件，按模式复现正常宿主、启动即崩溃、运行中崩溃、不回心跳与协议违规，因此这里覆盖的是
 * 契约 [docs/widget-host.md] §1、§2、§4 真正依赖的进程边界，而不是被 mock 掉的连接：
 * - 正常握手 + `widget.list` 往返、`widget.setVisible` 的 `*` 语义；
 * - 令牌不符、协议版本不符被拒（宿主被结束并按预算停止重启）；
 * - 启动即崩溃 → 退避重启 → 预算耗尽后 `GaveUp`；
 * - 运行中被外部结束（等同 `taskkill`）→ 自动重启并重新握手；
 * - 不回心跳 → 连续超时后结束宿主并重启；
 * - 关闭时先发 `host.shutdown`、宿主回响应后进程才退出，且不记为崩溃；
 * - 反方向请求（宿主把 `widget.list` 当请求发来）→ 断开并重启；
 * - 没有令牌的宿主要立刻退出（用户双击 exe 的路径）。
 *
 * @note
 * - 全部超时都通过 `WidgetHostSupervisor::Options`（`MYDOCK_TESTING` 门控）注入成毫秒级小值，
 *   否则单条崩溃用例要等 16 秒退避。
 * - 用例不写真实的 `AppConfigLocation`：假宿主不落盘实例数据，临时文件只放在 `QTemporaryDir`。
 * - 无 GUI 依赖（`QTEST_GUILESS_MAIN`），因此不加 `QT_QPA_PLATFORM`、不进沙盒 GUI 用例。
 */

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonObject>
#include <QList>
#include <QLoggingCategory>
#include <QPoint>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QtTest>
#include <functional>
#include <memory>

#include "fakes/FakeWidgetHost.hpp"
#include "widgets/host/WidgetHostSupervisor.hpp"
#include "widgets/host/WidgetHostSupervisorTestApi.hpp"
#include "widgets/host/WidgetProtocol.hpp"
#include "widgets/host/WidgetTypes.hpp"

Q_LOGGING_CATEGORY(lcTestHostSupervisor, "mydock.test.WidgetHostSupervisor")

using my_dock::test::FakeHostMode;
using my_dock::test::fakeHostModeName;
using my_dock::widgets::tokenEnvironmentVariable;
using my_dock::widgets::WidgetHostSupervisor;
using my_dock::widgets::WidgetHostSupervisorTestApi;

namespace
{
// ---- 注入给监督者的小值：毫秒级，保证用例在 1 秒量级内跑完 ----

/// 握手超时。
constexpr qint32 kTestHandshakeTimeoutMs = 400;
/// 请求响应超时。
constexpr qint32 kTestRequestTimeoutMs = 400;
/// 正常退出等待。
constexpr qint32 kTestShutdownTimeoutMs = 300;
/// 心跳间隔。
constexpr qint32 kTestPingIntervalMs = 100;
/// 单次心跳超时。
constexpr qint32 kTestPingTimeoutMs = 60;
/// 退避起始间隔。
constexpr qint32 kTestBackoffBaseMs = 10;
/// 退避上限。
constexpr qint32 kTestBackoffMaxMs = 40;
/// 崩溃预算窗口（用例里不关心窗口，只要不把记录裁掉）。
constexpr qint32 kTestBudgetWindowMs = 60000;

/// 管道名序号：同一进程内多条用例共用一个 ctest 进程，名字必须唯一。
qint32 s_pipeCounter = 0;

/**
 * @brief 一条用例的运行环境：临时目录、假宿主日志、被驱动的监督者。
 *
 * @note 成员声明顺序决定析构顺序：`supervisor` 最后声明、最先析构，因此临时目录一定在
 *       宿主进程被结束时仍然有效（假宿主还在往里写日志）。
 */
struct Fixture
{
    QTemporaryDir directory;                           ///< 日志与临时文件的落脚点
    QString pipeName;                                  ///< 本次用例专用的管道名
    QString logPath;                                   ///< 假宿主日志文件
    std::unique_ptr<WidgetHostSupervisor> supervisor;  ///< 被测对象
    qint32 readyCount{0};                              ///< 收到 `hostReady` 的次数
    qint32 errorCount{0};                              ///< 收到 `hostError` 的次数
    qint32 restartingCount{0};                         ///< 进入 `Restarting` 的次数

    /**
     * @brief 按模式搭好监督者与假宿主环境。
     * @param mode 假宿主行为模式。
     * @param budgetCount 崩溃预算次数（超出即停止重启）。
     * @param handshakeTimeoutMs 握手超时（默认注入毫秒级小值）。
     * @param slowHelloMs `slow-hello` 模式下假宿主连上之前的等待时间（0 表示不等）。
     */
    void build(FakeHostMode mode, qint32 budgetCount,
               qint32 handshakeTimeoutMs = kTestHandshakeTimeoutMs, qint32 slowHelloMs = 0);

    /**
     * @brief 等状态变为目标值。
     * @param wanted 目标状态。
     * @param timeoutMs 超时（毫秒）。
     * @return 达到目标状态返回 true。
     */
    bool waitForState(WidgetHostSupervisor::HostState wanted, qint32 timeoutMs = 5000);

    /**
     * @brief 等某个条件成立（期间转动事件循环）。
     * @param predicate 条件。
     * @param timeoutMs 超时（毫秒）。
     * @return 条件成立返回 true。
     */
    bool waitFor(const std::function<bool()>& predicate, qint32 timeoutMs = 5000);

    /// @brief 读假宿主日志的所有行；文件不存在时返回空列表。
    QStringList logLines() const;

    /**
     * @brief 日志里是否出现过某段文本。
     * @param text 待查文本。
     * @return 出现过返回 true。
     */
    bool logContains(const QString& text) const;
};

void Fixture::build(FakeHostMode mode, qint32 budgetCount, qint32 handshakeTimeoutMs,
                    qint32 slowHelloMs)
{
    pipeName = QStringLiteral("my_dock-widgets-test-%1-%2")
                   .arg(QCoreApplication::applicationPid())
                   .arg(++s_pipeCounter);
    logPath = directory.filePath(QStringLiteral("fake-host.log"));

    // 假宿主从环境变量取模式、管道名与日志路径：QProcess 会把它继承给自己的子进程
    qputenv("MYDOCK_FAKE_MODE", fakeHostModeName(mode).toUtf8());
    qputenv("MYDOCK_FAKE_PIPE", pipeName.toUtf8());
    qputenv("MYDOCK_FAKE_LOG", logPath.toUtf8());
    if (slowHelloMs > 0)
    {
        qputenv("MYDOCK_FAKE_SLOW_HELLO_MS", QByteArray::number(slowHelloMs));
    }
    else
    {
        // 上一条用例可能设过：不清理会串到后面的用例里
        qunsetenv("MYDOCK_FAKE_SLOW_HELLO_MS");
    }

    WidgetHostSupervisor::Options options;
    options.hostExecutablePath = QStringLiteral(MYDOCK_FAKE_HOST_PATH);
    options.pipeName = pipeName;
    options.handshakeTimeoutMs = handshakeTimeoutMs;
    options.requestTimeoutMs = kTestRequestTimeoutMs;
    options.shutdownTimeoutMs = kTestShutdownTimeoutMs;
    options.pingIntervalMs = kTestPingIntervalMs;
    options.pingTimeoutMs = kTestPingTimeoutMs;
    options.backoffBaseMs = kTestBackoffBaseMs;
    options.backoffMaxMs = kTestBackoffMaxMs;
    options.crashBudgetWindowMs = kTestBudgetWindowMs;
    options.crashBudgetCount = budgetCount;

    supervisor = WidgetHostSupervisorTestApi::create(options);
    // 用 lambda 计数而不是 QSignalSpy：枚举参数走 QVariant 取值的写法既脆弱又难读
    QObject::connect(supervisor.get(), &WidgetHostSupervisor::hostReady, supervisor.get(),
                     [this](qint32, QStringList)
                     {
                         readyCount += 1;
                     });
    QObject::connect(supervisor.get(), &WidgetHostSupervisor::hostError, supervisor.get(),
                     [this](QString)
                     {
                         errorCount += 1;
                     });
    QObject::connect(supervisor.get(), &WidgetHostSupervisor::hostStateChanged, supervisor.get(),
                     [this](WidgetHostSupervisor::HostState state)
                     {
                         if (state == WidgetHostSupervisor::HostState::Restarting)
                         {
                             restartingCount += 1;
                         }
                     });
}

bool Fixture::waitForState(WidgetHostSupervisor::HostState wanted, qint32 timeoutMs)
{
    return waitFor(
        [this, wanted]()
        {
            return supervisor->state() == wanted;
        },
        timeoutMs);
}

bool Fixture::waitFor(const std::function<bool()>& predicate, qint32 timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs)
    {
        if (predicate())
        {
            return true;
        }
        QTest::qWait(10);
    }
    return predicate();
}

QStringList Fixture::logLines() const
{
    QFile file(logPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return QStringList();
    }
    const QString text = QString::fromUtf8(file.readAll());
    return text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

bool Fixture::logContains(const QString& text) const
{
    for (const QString& line : logLines())
    {
        if (line.contains(text))
        {
            return true;
        }
    }
    return false;
}
}  // namespace

/**
 * @brief 宿主监督者的进程级用例。
 */
class HostSupervisorTest final : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 每条用例前清掉假宿主的环境变量，避免互相污染。
    void init();

    /// @brief 用例结束后同样清环境，监督者由 Fixture 析构负责结束。
    void cleanup();

    /// @brief 正常握手后 `widget.list` 往返，实例列表落到监督者缓存。
    void handshakeAndList_roundTrip();

    /// @brief 令牌错误：拒绝握手、不进入 Ready、按预算停止重启。
    void badToken_rejected();

    /// @brief 协议版本不符：同样拒绝并停止重启。
    void badProtocol_rejected();

    /// @brief 启动即崩溃：退避重启若干次后按预算停止。
    void crashOnStart_restartsThenGivesUp();

    /// @brief 运行中被外部结束（等同 taskkill）：自动重启并重新握手。
    void crashWhileRunning_restarts();

    /// @brief 握手成功后立刻退出：同样被当成崩溃并重启。
    void crashAfterHello_restarts();

    /// @brief 不回心跳：连续超时后结束宿主并重启。
    void noHeartbeat_killedAndRestarted();

    /// @brief 冷启动很慢但仍在超时内：正常进入 Ready，不被误杀。
    void slowHandshake_withinTimeout_becomesReady();

    /// @brief 冷启动超过握手超时：仍然按超时处理（结束并重启），界限不被放宽成「永不超时」。
    void slowHandshake_beyondTimeout_isRestarted();

    /// @brief 关闭：先发 `host.shutdown`，宿主回响应后退出，且不记成崩溃。
    void shutdown_sendsHostShutdownFirst();

    /// @brief 全量可见性：`*` 原样发给宿主，不报失败。
    void setAllVisible_sendsWildcard();

    /// @brief 反方向请求：宿主把 dock→宿主方法当请求发来时断开并重启。
    void reverseRequest_disconnectsAndRestarts();

    /// @brief 没有令牌的宿主进程必须立刻退出（用户双击 exe 的路径）。
    void noToken_hostExitsImmediately();
};

void HostSupervisorTest::init()
{
    qunsetenv("MYDOCK_FAKE_MODE");
    qunsetenv("MYDOCK_FAKE_PIPE");
    qunsetenv("MYDOCK_FAKE_LOG");
}

void HostSupervisorTest::cleanup()
{
    qunsetenv("MYDOCK_FAKE_MODE");
    qunsetenv("MYDOCK_FAKE_PIPE");
    qunsetenv("MYDOCK_FAKE_LOG");
}

void HostSupervisorTest::handshakeAndList_roundTrip()
{
    Fixture fixture;
    fixture.build(FakeHostMode::Normal, 5);
    QSignalSpy failed(fixture.supervisor.get(), &WidgetHostSupervisor::commandFailed);
    QSignalSpy instances(fixture.supervisor.get(), &WidgetHostSupervisor::instancesChanged);

    fixture.supervisor->start();
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::Ready));
    QCOMPARE(fixture.readyCount, 1);
    QVERIFY(fixture.supervisor->isHostRunning());
    QVERIFY(fixture.supervisor->hostProcessId() > 0);
    // 假宿主声明了两种类型，握手响应里应该带过来
    QCOMPARE(fixture.supervisor->hostWidgetTypes(),
             QStringList({QStringLiteral("clock"), QStringLiteral("calendar")}));
    QVERIFY(fixture.logContains(QStringLiteral("hello:ok")));

    fixture.supervisor->widgetList();
    QVERIFY(fixture.waitFor(
        [&fixture]()
        {
            return fixture.supervisor->instances().size() == 1;
        }));
    QCOMPARE(instances.count(), 1);
    const my_dock::widgets::WidgetInstance instance = fixture.supervisor->instances().first();
    QCOMPARE(instance.id, QStringLiteral("w-fake"));
    QCOMPARE(static_cast<qint32>(instance.type),
             static_cast<qint32>(my_dock::widgets::WidgetType::Clock));
    QCOMPARE(instance.pos, QPoint(10, 20));
    // 整条链路没有失败上报
    QCOMPARE(failed.count(), 0);
}

void HostSupervisorTest::badToken_rejected()
{
    Fixture fixture;
    fixture.build(FakeHostMode::BadToken, 2);
    fixture.supervisor->start();

    // 令牌不符：不进入 Ready，并按预算（超过 2 次）停止重启
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::GaveUp, 8000));
    QCOMPARE(fixture.readyCount, 0);
    QVERIFY(fixture.restartingCount >= 1);
    QVERIFY(fixture.errorCount >= 1);
    QVERIFY(!fixture.supervisor->isHostRunning());
}

void HostSupervisorTest::badProtocol_rejected()
{
    Fixture fixture;
    fixture.build(FakeHostMode::BadProtocol, 2);
    fixture.supervisor->start();

    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::GaveUp, 8000));
    QCOMPARE(fixture.readyCount, 0);
    QVERIFY(!fixture.supervisor->isHostRunning());
}

void HostSupervisorTest::crashOnStart_restartsThenGivesUp()
{
    Fixture fixture;
    fixture.build(FakeHostMode::CrashOnStart, 2);
    fixture.supervisor->start();

    // 预算 2 表示窗口内崩溃超过 2 次（第 3 次）即停止
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::GaveUp, 8000));
    QCOMPARE(fixture.readyCount, 0);
    QVERIFY2(fixture.restartingCount >= 2,
             qPrintable(QStringLiteral("restarting=%1").arg(fixture.restartingCount)));
    // 停止重启后进程不能还在跑
    QVERIFY(!fixture.supervisor->isHostRunning());
}

void HostSupervisorTest::crashWhileRunning_restarts()
{
    Fixture fixture;
    fixture.build(FakeHostMode::Normal, 50);
    fixture.supervisor->start();
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::Ready));
    const qint64 firstPid = fixture.supervisor->hostProcessId();
    QVERIFY(firstPid > 0);

    // 等价于外部 taskkill：从外部强制结束宿主进程
    const qint32 killResult = QProcess::execute(
        QStringLiteral("taskkill"),
        {QStringLiteral("/F"), QStringLiteral("/PID"), QString::number(firstPid)});
    qCInfo(lcTestHostSupervisor) << "taskkill result" << killResult;

    QVERIFY(fixture.waitFor(
        [&fixture, firstPid]()
        {
            const qint64 current = fixture.supervisor->hostProcessId();
            return current > 0 && current != firstPid;
        },
        8000));
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::Ready, 8000));
    QCOMPARE(fixture.readyCount, 2);
    QVERIFY(fixture.restartingCount >= 1);
}

void HostSupervisorTest::crashAfterHello_restarts()
{
    Fixture fixture;
    fixture.build(FakeHostMode::CrashAfterHello, 50);
    fixture.supervisor->start();

    // 握手能成功（宿主先回 hello:ok 再退出），随后立刻退出 = 运行中崩溃，必须重启
    QVERIFY(fixture.waitFor(
        [&fixture]()
        {
            return fixture.readyCount >= 2;
        },
        8000));
    QVERIFY(fixture.restartingCount >= 1);
    QVERIFY(fixture.logContains(QStringLiteral("crash:after-hello")));
}

void HostSupervisorTest::noHeartbeat_killedAndRestarted()
{
    Fixture fixture;
    // 预算放宽：本用例关心的是「被杀 + 重启」，不是预算耗尽
    fixture.build(FakeHostMode::NoHeartbeat, 50);
    fixture.supervisor->start();
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::Ready));
    const qint64 firstPid = fixture.supervisor->hostProcessId();
    QVERIFY(firstPid > 0);

    // 3 次连续心跳超时（100 ms 间隔 + 60 ms 超时）后必须被杀掉并重启
    QVERIFY(fixture.waitFor(
        [&fixture, firstPid]()
        {
            const qint64 current = fixture.supervisor->hostProcessId();
            return current > 0 && current != firstPid;
        },
        8000));
    QVERIFY(fixture.errorCount >= 1);
    QVERIFY(fixture.logContains(QStringLiteral("ping:ignored")));
}

void HostSupervisorTest::slowHandshake_withinTimeout_becomesReady()
{
    // 冷启动慢（真实宿主加载 Qt + FFmpeg 实测 2.8 秒）不等于握手失败：只要在超时内
    // 连上就必须正常进入 Ready，不能被杀掉重启
    Fixture fixture;
    fixture.build(FakeHostMode::SlowHello, 5, 1200, 700);
    fixture.supervisor->start();
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::Ready, 8000));
    QCOMPARE(fixture.readyCount, 1);
    QCOMPARE(fixture.restartingCount, 0);
    QVERIFY(fixture.supervisor->isHostRunning());
    QVERIFY(fixture.logContains(QStringLiteral("hello:ok")));
}

void HostSupervisorTest::slowHandshake_beyondTimeout_isRestarted()
{
    // 超过握手超时仍按超时处理：结束进程并重启，说明界限仍然生效（没有为了冷启动放宽成永不超时）。
    // 这条路径只记日志并重启（`failProtocol`），不发 hostError，因此断言「从未 Ready + 进入重启」
    Fixture fixture;
    fixture.build(FakeHostMode::SlowHello, 50, 400, 1500);
    fixture.supervisor->start();
    QVERIFY(fixture.waitFor(
        [&fixture]()
        {
            return fixture.restartingCount >= 1;
        },
        8000));
    QCOMPARE(fixture.readyCount, 0);
}

void HostSupervisorTest::shutdown_sendsHostShutdownFirst()
{
    Fixture fixture;
    fixture.build(FakeHostMode::Normal, 50);
    fixture.supervisor->start();
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::Ready));

    fixture.supervisor->shutdownHost();
    // 正常关闭：进程退出后状态是 Stopped（不是 Restarting/GaveUp），说明没记成崩溃
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::Stopped, 8000));
    QVERIFY(!fixture.supervisor->isHostRunning());
    QVERIFY(fixture.restartingCount == 0);

    // 顺序证据：假宿主先收到 host.shutdown、回响应并落盘，进程才退出
    const QStringList lines = fixture.logLines();
    const qsizetype shutdownIndex = lines.indexOf(QStringLiteral("recv:host.shutdown"));
    const qsizetype flushedIndex = lines.indexOf(QStringLiteral("shutdown:flushed"));
    QVERIFY2(shutdownIndex >= 0, qPrintable(lines.join(QLatin1Char('|'))));
    QVERIFY(flushedIndex > shutdownIndex);
}

void HostSupervisorTest::setAllVisible_sendsWildcard()
{
    Fixture fixture;
    fixture.build(FakeHostMode::Normal, 50);
    fixture.supervisor->start();
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::Ready));
    QSignalSpy failed(fixture.supervisor.get(), &WidgetHostSupervisor::commandFailed);

    fixture.supervisor->setAllVisible(false);
    QVERIFY(fixture.waitFor(
        [&fixture]()
        {
            return fixture.logContains(QStringLiteral("recv:widget.setVisible"));
        }));
    // `*` 是契约 §3 的全量语义：宿主收到的 instanceId 必须原样是 "*"
    QVERIFY(fixture.logContains(QStringLiteral("param:instanceId:*")));
    QCOMPARE(failed.count(), 0);
}

void HostSupervisorTest::reverseRequest_disconnectsAndRestarts()
{
    Fixture fixture;
    // 预算 1：第 2 次失败就停止重启，用例不用等很多轮
    fixture.build(FakeHostMode::ReverseRequest, 1);
    fixture.supervisor->start();

    QVERIFY(fixture.waitFor(
        [&fixture]()
        {
            return fixture.readyCount >= 1;
        }));
    // 反方向请求被判为协议错误：宿主被杀，并在预算耗尽后停止重启
    QVERIFY(fixture.waitForState(WidgetHostSupervisor::HostState::GaveUp, 8000));
    QVERIFY(!fixture.supervisor->isHostRunning());
    QVERIFY(fixture.logContains(QStringLiteral("send:reverse-request")));
}

void HostSupervisorTest::noToken_hostExitsImmediately()
{
    // 直接拉起假宿主，但把令牌从环境里删掉：模拟用户双击 exe
    QProcess host;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.remove(tokenEnvironmentVariable());
    host.setProcessEnvironment(environment);
    host.setProgram(QStringLiteral(MYDOCK_FAKE_HOST_PATH));
    host.start();
    QVERIFY(host.waitForStarted(5000));
    QVERIFY(host.waitForFinished(8000));
    // 没有令牌的宿主不连管道、立刻退出（正常退出而不是崩溃）
    QCOMPARE(host.exitStatus(), QProcess::NormalExit);
    QCOMPARE(host.exitCode(), 1);
}

QTEST_GUILESS_MAIN(HostSupervisorTest)
#include "tst_hostsupervisor.moc"
