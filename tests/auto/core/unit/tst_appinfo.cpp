/**
 * @file   tst_appinfo.cpp
 * @brief  AppInfo 单元测试：验证应用名与构建期版本号。
 *
 * @details
 * 只覆盖纯逻辑，不创建窗口，使用 QTEST_GUILESS_MAIN，
 * 保证在无桌面会话的 CI 环境也能运行。
 */
#include <QRegularExpression>
#include <QString>

#include <QtTest/QtTest>

#include "core/AppInfo.hpp"

namespace
{
/**
 * @brief 判断字符串是否为 MAJOR.MINOR.PATCH 形式的语义化版本。
 * @param version 待校验的版本字符串。
 * @return 匹配返回 true，否则返回 false。
 */
bool isSemanticVersion(const QString& version)
{
    const QRegularExpression pattern(QStringLiteral("^\\d+\\.\\d+\\.\\d+$"));
    return pattern.match(version).hasMatch();
}
}  // namespace

/**
 * @brief AppInfo 测试夹具。
 */
class AppInfoTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 应用名必须稳定，配置目录与窗口标题都依赖它。
     */
    void appNameIsStable();

    /**
     * @brief 构建期写入的版本号必须存在且符合语义化版本格式。
     */
    void appVersionIsSemantic();
};

void AppInfoTest::appNameIsStable()
{
    QCOMPARE(my_dock::core::appName(), QStringLiteral("my_dock"));
}

void AppInfoTest::appVersionIsSemantic()
{
    const QString version = my_dock::core::appVersion();
    QVERIFY2(!version.isEmpty(), "version string is empty");
    QVERIFY2(isSemanticVersion(version), qPrintable("unexpected version: " + version));
}

QTEST_GUILESS_MAIN(AppInfoTest)

#include "tst_appinfo.moc"
