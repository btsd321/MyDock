/**
 * @file   tst_wallpaperproject.cpp
 * @brief  创意工坊 `project.json` 解析与类型推断的单元测试。
 *
 * @details 覆盖显式 type（大小写不敏感）、type 缺失 / 类型不符时按扩展名推断、
 *          不认识的 type 落到 scene、缺 file 与非法输入的失败路径、超大输入拒绝。
 */
#include <QByteArray>
#include <QString>
#include <QTest>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/source/WallpaperProject.hpp"

using my_dock::wallpaper::source::parseWallpaperProject;
using my_dock::wallpaper::source::ProjectType;
using my_dock::wallpaper::source::WallpaperProject;

Q_DECLARE_METATYPE(ProjectType)

/**
 * @brief project.json 解析测试夹具。
 */
class WallpaperProjectTest : public QObject
{
    Q_OBJECT

private slots:
    void parse_realVideoProject_readsAllFields();
    void parse_declaredType_caseInsensitive_data();
    void parse_declaredType_caseInsensitive();
    void parse_missingType_inferredFromSuffix_data();
    void parse_missingType_inferredFromSuffix();
    void parse_unknownType_fallsBackToScene();
    void parse_nonStringFields_degradeSafely();
    void parse_missingFile_fails();
    void parse_invalidInput_fails();
    void parse_oversizedInput_rejected();
};

void WallpaperProjectTest::parse_realVideoProject_readsAllFields()
{
    // 与本机实测的 video 项目一致
    const QByteArray json = R"({"type": "video", "file": "草神白4k桌面版.mp4",
        "preview": "preview.jpg", "title": "【白丝版】小草神雪糕 4K"})";
    QString error;
    const std::optional<WallpaperProject> project = parseWallpaperProject(json, &error);
    QVERIFY2(project.has_value(), qPrintable(error));
    QCOMPARE(project->type, ProjectType::Video);
    QCOMPARE(project->file, QStringLiteral("草神白4k桌面版.mp4"));
    QCOMPARE(project->preview, QStringLiteral("preview.jpg"));
    QCOMPARE(project->title, QStringLiteral("【白丝版】小草神雪糕 4K"));
}

void WallpaperProjectTest::parse_declaredType_caseInsensitive_data()
{
    QTest::addColumn<QString>("declared");
    QTest::addColumn<ProjectType>("expected");
    QTest::newRow("scene") << QStringLiteral("scene") << ProjectType::Scene;
    QTest::newRow("Video") << QStringLiteral("Video") << ProjectType::Video;
    QTest::newRow("WEB") << QStringLiteral("WEB") << ProjectType::Web;
    QTest::newRow("Application") << QStringLiteral("Application") << ProjectType::Application;
}

void WallpaperProjectTest::parse_declaredType_caseInsensitive()
{
    QFETCH(QString, declared);
    QFETCH(ProjectType, expected);
    // 主文件名故意给成 mp4：显式 type 优先于扩展名
    const QByteArray json =
        QStringLiteral(R"({"type": "%1", "file": "main.mp4"})").arg(declared).toUtf8();
    const std::optional<WallpaperProject> project = parseWallpaperProject(json, nullptr);
    QVERIFY(project.has_value());
    QCOMPARE(project->type, expected);
}

void WallpaperProjectTest::parse_missingType_inferredFromSuffix_data()
{
    QTest::addColumn<QString>("file");
    QTest::addColumn<ProjectType>("expected");
    QTest::newRow("mp4") << QStringLiteral("a.mp4") << ProjectType::Video;
    QTest::newRow("WEBM") << QStringLiteral("a.WEBM") << ProjectType::Video;
    QTest::newRow("mkv") << QStringLiteral("a.mkv") << ProjectType::Video;
    QTest::newRow("Avi") << QStringLiteral("a.Avi") << ProjectType::Video;
    QTest::newRow("mov") << QStringLiteral("a.mov") << ProjectType::Video;
    QTest::newRow("html") << QStringLiteral("index.html") << ProjectType::Web;
    QTest::newRow("HTM") << QStringLiteral("index.HTM") << ProjectType::Web;
    QTest::newRow("pkg") << QStringLiteral("scene.pkg") << ProjectType::Scene;
    QTest::newRow("json") << QStringLiteral("scene.json") << ProjectType::Scene;
    QTest::newRow("noSuffix") << QStringLiteral("scene") << ProjectType::Scene;
}

void WallpaperProjectTest::parse_missingType_inferredFromSuffix()
{
    QFETCH(QString, file);
    QFETCH(ProjectType, expected);
    const QByteArray json = QStringLiteral(R"({"file": "%1"})").arg(file).toUtf8();
    const std::optional<WallpaperProject> project = parseWallpaperProject(json, nullptr);
    QVERIFY(project.has_value());
    QCOMPARE(project->type, expected);
}

void WallpaperProjectTest::parse_unknownType_fallsBackToScene()
{
    const std::optional<WallpaperProject> project =
        parseWallpaperProject(R"({"type": "preset", "file": "main.mp4"})", nullptr);
    QVERIFY(project.has_value());
    QCOMPARE(project->type, ProjectType::Scene);
}

void WallpaperProjectTest::parse_nonStringFields_degradeSafely()
{
    // type 不是字符串按缺失处理（走扩展名推断）；title / preview 类型不符按空处理
    const std::optional<WallpaperProject> project = parseWallpaperProject(
        R"({"type": 1, "file": "a.webm", "title": ["x"], "preview": {"p": 1}})", nullptr);
    QVERIFY(project.has_value());
    QCOMPARE(project->type, ProjectType::Video);
    QVERIFY(project->title.isEmpty());
    QVERIFY(project->preview.isEmpty());
}

void WallpaperProjectTest::parse_missingFile_fails()
{
    QString error;
    QVERIFY(!parseWallpaperProject(R"({"type": "scene"})", &error).has_value());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(!parseWallpaperProject(R"({"type": "scene", "file": ""})", &error).has_value());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(!parseWallpaperProject(R"({"type": "scene", "file": 7})", &error).has_value());
    QVERIFY(!error.isEmpty());
}

void WallpaperProjectTest::parse_invalidInput_fails()
{
    QString error;
    QVERIFY(!parseWallpaperProject("{not json", &error).has_value());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(!parseWallpaperProject(R"(["file", "a.mp4"])", &error).has_value());
    QVERIFY(!error.isEmpty());

    QVERIFY(!parseWallpaperProject(QByteArray(), nullptr).has_value());
}

void WallpaperProjectTest::parse_oversizedInput_rejected()
{
    const QByteArray valid = R"({"type": "video", "file": "a.mp4"})";
    QByteArray oversized = valid;
    oversized.append(
        QByteArray(static_cast<qsizetype>(my_dock::wallpaper::format::kMaxJsonDocumentBytes) -
                       valid.size() + 1,
                   ' '));
    QString error;
    QVERIFY(!parseWallpaperProject(oversized, &error).has_value());
    QVERIFY(!error.isEmpty());
}

QTEST_GUILESS_MAIN(WallpaperProjectTest)

#include "tst_wallpaperproject.moc"
