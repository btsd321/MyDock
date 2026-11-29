/**
 * @file   tst_launchpadbackdrop.cpp
 * @brief  `LaunchPadBackdrop` 的缓存与失败重试用例。
 *
 * @details
 * 背景位图要整屏解码 + 模糊，因此缓存规则必须是「参数没变就不重做」，而失败又必须是
 * 「可以重试、日志只打一次」。这里用不存在的路径制造渲染失败，逐条钉住：
 * - 请求无效（路径为空）返回 false 且没有位图；
 * - 渲染失败仍然「走了生成路径」（返回 true），但不落缓存键，下次还能重试；
 * - 同一张坏壁纸连续失败只告警一次。
 */
#include <QRegularExpression>
#include <QSignalSpy>

#include <QtTest/QtTest>

#include "ui/launchpad/LaunchPadBackdrop.hpp"

namespace
{
using my_dock::ui::LaunchPadBackdrop;
using my_dock::ui::LaunchPadBackdropRequest;

/// 统计最近一次 warning 的条数，用来断言「只打一次」。
qint32 g_warningCount = 0;
QtMessageHandler g_previousHandler = nullptr;

/// @brief 只统计 warning 的消息处理器。
void countWarnings(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (type == QtWarningMsg)
    {
        ++g_warningCount;
    }
    if (g_previousHandler != nullptr)
    {
        g_previousHandler(type, context, message);
    }
}

/**
 * @brief 造一个指向不存在文件的请求。
 * @param path 壁纸路径。
 * @return 请求对象。
 */
LaunchPadBackdropRequest makeRequest(const QString& path)
{
    LaunchPadBackdropRequest request;
    request.path = path;
    request.logicalSize = QSize(800, 600);
    request.devicePixelRatio = 1.0;
    request.blur = 0;
    return request;
}
}  // namespace

/**
 * @brief 背景缓存用例。
 */
class LaunchPadBackdropTest : public QObject
{
    Q_OBJECT

private slots:
    void invalidRequestYieldsNoPixmap();
    void failedRenderIsRetryableButNotCached();
    void repeatedFailureWarnsOnce();
    void changingWallpaperWarnsAgain();
};

void LaunchPadBackdropTest::invalidRequestYieldsNoPixmap()
{
    LaunchPadBackdrop backdrop;
    LaunchPadBackdropRequest request = makeRequest(QString());
    QVERIFY(!backdrop.refresh(request));
    QVERIFY(backdrop.isNull());
    QVERIFY(backdrop.key().isEmpty());
}

void LaunchPadBackdropTest::failedRenderIsRetryableButNotCached()
{
    LaunchPadBackdrop backdrop;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString missing = dir.filePath(QStringLiteral("missing.png"));

    // 渲染失败也算「走了生成路径」，但缓存键为空：下次还能重试
    QVERIFY(backdrop.refresh(makeRequest(missing)));
    QVERIFY(backdrop.isNull());
    QVERIFY(backdrop.key().isEmpty());
    QVERIFY(backdrop.refresh(makeRequest(missing)));
    QVERIFY(backdrop.key().isEmpty());
}

void LaunchPadBackdropTest::repeatedFailureWarnsOnce()
{
    LaunchPadBackdrop backdrop;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString missing = dir.filePath(QStringLiteral("missing.png"));

    g_warningCount = 0;
    g_previousHandler = qInstallMessageHandler(countWarnings);
    backdrop.refresh(makeRequest(missing));
    backdrop.refresh(makeRequest(missing));
    backdrop.refresh(makeRequest(missing));
    qInstallMessageHandler(g_previousHandler);
    g_previousHandler = nullptr;

    // 同一张坏壁纸只提醒一次，避免每次重试都刷日志
    QCOMPARE(g_warningCount, 1);
}

void LaunchPadBackdropTest::changingWallpaperWarnsAgain()
{
    LaunchPadBackdrop backdrop;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(QStringLiteral("first.png"));
    const QString second = dir.filePath(QStringLiteral("second.png"));

    g_warningCount = 0;
    g_previousHandler = qInstallMessageHandler(countWarnings);
    backdrop.refresh(makeRequest(first));
    backdrop.refresh(makeRequest(QString()));
    backdrop.refresh(makeRequest(second));
    qInstallMessageHandler(g_previousHandler);
    g_previousHandler = nullptr;

    // 换成另一张坏壁纸后要重新提醒（复位发生在「请求无效」这条路径上）
    QCOMPARE(g_warningCount, 2);
}

QTEST_MAIN(LaunchPadBackdropTest)
#include "tst_launchpadbackdrop.moc"
