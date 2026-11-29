/**
 * @file   tst_launchtarget.cpp
 * @brief  `core::analyzeLaunchTarget()` 的分类用例。
 *
 * @details
 * 目标分类是启动台落盘校验、图标设置对话框的保存按钮、右键「在资源管理器里定位」
 * 与条目打开四个调用点共用的判据，用例按类别逐项钉住：
 * - 空串与全空白 → `Empty`；
 * - 绝对路径 → `LocalPath`，并单独断言 `exists` 是否随文件存在而变化；
 * - 带 scheme 的网址（含自定义协议）→ `Url`，首尾空白先被去掉；
 * - 相对路径 → `Unusable`，不能因为「看起来像路径」就被放行。
 */
#include <QFile>
#include <QTemporaryDir>
#include <QUrl>

#include <QtTest/QtTest>

#include "core/LaunchTarget.hpp"

namespace
{
using my_dock::core::analyzeLaunchTarget;
using my_dock::core::launchTargetExists;
using my_dock::core::LaunchTargetKind;

/**
 * @brief 分类结果与去空白后的文本一起断言。
 * @param input 原始输入。
 * @param expected 期望类别。
 * @param expectedText 期望的 `text` 字段。
 */
void expectKind(const QString& input, LaunchTargetKind expected, const QString& expectedText)
{
    const auto parsed = analyzeLaunchTarget(input);
    QCOMPARE(static_cast<int>(parsed.kind), static_cast<int>(expected));
    QCOMPARE(parsed.text, expectedText);
}
}  // namespace

/**
 * @brief 启动目标分类用例。
 */
class LaunchTargetTest : public QObject
{
    Q_OBJECT

private slots:
    void emptyInputIsEmpty();
    void blankInputIsEmpty();
    void existingAbsolutePathIsLocalPath();
    void missingAbsolutePathIsLocalPath();
    void existenceProbeOnlyAppliesToLocalPaths();
    void urlsAreUrl();
    void customSchemeIsUrl();
    void relativePathIsUnusable();
    void surroundingWhitespaceIsTrimmed();
};

void LaunchTargetTest::emptyInputIsEmpty()
{
    expectKind(QString(), LaunchTargetKind::Empty, QString());
}

void LaunchTargetTest::blankInputIsEmpty()
{
    expectKind(QStringLiteral("   \t  "), LaunchTargetKind::Empty, QString());
}

void LaunchTargetTest::existingAbsolutePathIsLocalPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = dir.filePath(QStringLiteral("app.exe"));
    QFile file(filePath);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();

    const auto parsed = analyzeLaunchTarget(filePath);
    QCOMPARE(static_cast<int>(parsed.kind), static_cast<int>(LaunchTargetKind::LocalPath));
    QVERIFY(launchTargetExists(parsed));
}

void LaunchTargetTest::missingAbsolutePathIsLocalPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = dir.filePath(QStringLiteral("gone.exe"));

    const auto parsed = analyzeLaunchTarget(filePath);
    // 路径形态合法就算 LocalPath：是否可用由调用方按 exists 决定（定位时不要求存在）
    QCOMPARE(static_cast<int>(parsed.kind), static_cast<int>(LaunchTargetKind::LocalPath));
    QVERIFY(!launchTargetExists(parsed));
}

void LaunchTargetTest::existenceProbeOnlyAppliesToLocalPaths()
{
    // 探测只对 LocalPath 有意义：其余种类直接返回 false，不去碰文件系统
    QVERIFY(!launchTargetExists(analyzeLaunchTarget(QString())));
    QVERIFY(!launchTargetExists(analyzeLaunchTarget(QStringLiteral("https://example.com/a"))));
    QVERIFY(!launchTargetExists(analyzeLaunchTarget(QStringLiteral("relative/app.exe"))));
}

void LaunchTargetTest::urlsAreUrl()
{
    expectKind(QStringLiteral("https://example.com/app.exe"), LaunchTargetKind::Url,
               QStringLiteral("https://example.com/app.exe"));
    expectKind(QStringLiteral("http://127.0.0.1:8080/a"), LaunchTargetKind::Url,
               QStringLiteral("http://127.0.0.1:8080/a"));
}

void LaunchTargetTest::customSchemeIsUrl()
{
    // 自定义协议也是合法目标：scheme 长度大于 1，不会被当成盘符
    expectKind(QStringLiteral("steam://rungameid/1"), LaunchTargetKind::Url,
               QStringLiteral("steam://rungameid/1"));
    expectKind(QStringLiteral("mailto:someone@example.com"), LaunchTargetKind::Url,
               QStringLiteral("mailto:someone@example.com"));
}

void LaunchTargetTest::relativePathIsUnusable()
{
    expectKind(QStringLiteral("relative/app.exe"), LaunchTargetKind::Unusable,
               QStringLiteral("relative/app.exe"));
}

void LaunchTargetTest::surroundingWhitespaceIsTrimmed()
{
    expectKind(QStringLiteral("  https://example.com/x  "), LaunchTargetKind::Url,
               QStringLiteral("https://example.com/x"));
    expectKind(QStringLiteral("  relative.txt  "), LaunchTargetKind::Unusable,
               QStringLiteral("relative.txt"));
}

QTEST_GUILESS_MAIN(LaunchTargetTest)
#include "tst_launchtarget.moc"
