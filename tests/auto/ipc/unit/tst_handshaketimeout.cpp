/**
 * @file   tst_handshaketimeout.cpp
 * @brief  握手超时默认值的回归用例：必须给冷启动留够余量，且父子两端取同一个值。
 *
 * @details
 * 现场问题：辅助进程冷启动要加载 Qt + FFmpeg 等几十 MB 的 DLL，本机实测 2.8 秒；原来的
 * 3 秒握手超时把正常冷启动误判成「没有完成握手」，结束子进程再重启，启动台于是有几秒钟
 * 完全没有背景。这里用常量断言把「余量」固定下来，避免以后又被调回毫秒级；
 * 上限则防止有人把它改成「几乎不会超时」，让真正卡死的子进程一直占着管道。
 */
#include <QTest>
#include <QtGlobal>

#include "ipc/ChildConnection.hpp"
#include "ipc/IpcMessage.hpp"
#include "ipc/ProcessSupervisor.hpp"

using my_dock::ipc::ChildConnection;
using my_dock::ipc::kDefaultHandshakeTimeoutMs;
using my_dock::ipc::ProcessSupervisor;

namespace
{
/// 冷启动余量的下限：本机实测 2.8 秒，留三倍以上余量（安全软件扫描 / 机械盘会更慢）。
constexpr qint32 kMinColdStartBudgetMs = 10000;

/// 上限：超时再长就没有意义了，卡死的子进程会长时间占着管道。
constexpr qint32 kMaxReasonableTimeoutMs = 60000;
}  // namespace

/**
 * @brief 握手超时用例。
 */
class TestHandshakeTimeout : public QObject
{
    Q_OBJECT

private slots:
    void defaultTimeout_coversColdStart();
    void supervisorOptions_useDefault();
    void childOptions_useDefault();
};

void TestHandshakeTimeout::defaultTimeout_coversColdStart()
{
    QVERIFY2(kDefaultHandshakeTimeoutMs >= kMinColdStartBudgetMs,
             qPrintable(QStringLiteral("握手超时 %1 ms 不足以覆盖冷启动（实测 2.8 秒）")
                            .arg(kDefaultHandshakeTimeoutMs)));
    QVERIFY2(kDefaultHandshakeTimeoutMs <= kMaxReasonableTimeoutMs,
             qPrintable(QStringLiteral("握手超时 %1 ms 太长：卡死的子进程会长时间占着管道")
                            .arg(kDefaultHandshakeTimeoutMs)));
}

void TestHandshakeTimeout::supervisorOptions_useDefault()
{
    const ProcessSupervisor::Options options;
    QCOMPARE(options.handshakeTimeoutMs, kDefaultHandshakeTimeoutMs);
}

void TestHandshakeTimeout::childOptions_useDefault()
{
    // 父子两端必须用同一个默认值，否则一端先超时会单方面判定失败
    const ChildConnection::Options options;
    QCOMPARE(options.handshakeTimeoutMs, kDefaultHandshakeTimeoutMs);
}

QTEST_GUILESS_MAIN(TestHandshakeTimeout)

#include "tst_handshaketimeout.moc"
