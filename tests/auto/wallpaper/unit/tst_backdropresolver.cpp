/**
 * @file   tst_backdropresolver.cpp
 * @brief  启动台背景来源优先级判定的单元测试（注入假探测函数）。
 *
 * @details
 * 用内存里的「假文件系统」覆盖每一级：自定义路径、Wallpaper Engine 的 video / scene
 * （打包与松散）/ 图片 / web / application / 文件缺失 / 未运行 / 未安装 / config 损坏、
 * 系统壁纸，以及全部不可用与探测函数缺失的情况。
 */
#include <QByteArray>
#include <QHash>
#include <QSet>
#include <QString>
#include <QTest>
#include <variant>

#include "wallpaper/common/source/BackdropResolver.hpp"

using my_dock::wallpaper::BackdropPreference;
using my_dock::wallpaper::BackdropProbes;
using my_dock::wallpaper::BackdropRequest;
using my_dock::wallpaper::ImageSource;
using my_dock::wallpaper::resolveBackdrop;
using my_dock::wallpaper::SceneSource;
using my_dock::wallpaper::VideoSource;
using my_dock::wallpaper::WallpaperDescriptor;
using my_dock::wallpaper::WallpaperOrigin;

namespace
{
/// 假 WE 安装目录。
const QString kInstallDir = QStringLiteral("E:/we");
/// 假创意工坊项目目录。
const QString kProjectDir = QStringLiteral("E:/ws/431960/123");

/**
 * @brief 造一个「Wallpaper Engine 优先」的请求。
 * @return 偏好为 WE、未指定自定义路径的请求。
 * @note 旧用例默认走「自定义 → WE → 系统」链；新 API 必须显式给出偏好。
 */
BackdropRequest weRequest()
{
    BackdropRequest request;
    request.preference = BackdropPreference::WallpaperEngine;
    return request;
}

/**
 * @brief 内存里的假环境：文件内容表 + 普通文件集合 + 各项开关。
 */
struct FakeEnvironment
{
    QHash<QString, QByteArray> contents;     ///< 可读文件的内容
    QSet<QString> files;                     ///< 存在的普通文件
    QString installDir{kInstallDir};         ///< WE 安装目录
    bool running{true};                      ///< WE 是否在运行
    QString systemWallpaper;                 ///< 系统壁纸路径
    QString userName{QStringLiteral("me")};  ///< 当前用户名

    /**
     * @brief 加一个可读且存在的文件。
     * @param path 路径。
     * @param bytes 内容。
     */
    void addFile(const QString& path, const QByteArray& bytes = QByteArray())
    {
        contents.insert(path, bytes);
        files.insert(path);
    }

    /**
     * @brief 写一份 config.json：用户 me 的 Monitor0 / Monitor1 选中项。
     * @param monitor0 Monitor0 的主文件。
     * @param monitor1 Monitor1 的主文件；为空则不写。
     */
    void setConfig(const QString& monitor0, const QString& monitor1 = QString())
    {
        QString monitors = QStringLiteral(R"("Monitor0": {"file": "%1"})").arg(monitor0);
        if (!monitor1.isEmpty())
        {
            monitors += QStringLiteral(R"(, "Monitor1": {"file": "%1"})").arg(monitor1);
        }
        const QString json =
            QStringLiteral(
                R"({"me": {"general": {"wallpaperconfig": {"selectedwallpapers": {%1}}}}})")
                .arg(monitors);
        addFile(kInstallDir + QStringLiteral("/config.json"), json.toUtf8());
    }

    /**
     * @brief 生成绑定到本环境的探测函数（按引用捕获，环境必须比探测函数活得久）。
     * @return 探测函数集。
     */
    BackdropProbes probes() const
    {
        BackdropProbes result;
        result.wallpaperEngineInstallDir = [this]()
        {
            return installDir;
        };
        result.wallpaperEngineRunning = [this]()
        {
            return running;
        };
        result.readFile = [this](const QString& path) -> std::optional<QByteArray>
        {
            const auto it = contents.constFind(path);
            if (it == contents.constEnd())
            {
                return std::nullopt;
            }
            return *it;
        };
        result.isFile = [this](const QString& path)
        {
            return files.contains(path);
        };
        result.systemWallpaperPath = [this]()
        {
            return systemWallpaper;
        };
        result.currentUserName = [this]()
        {
            return userName;
        };
        return result;
    }
};

/**
 * @brief 取描述符里的来源路径（image / video）。
 * @param descriptor 描述符。
 * @return 路径；不是 image / video 时为空。
 */
QString pathOf(const WallpaperDescriptor& descriptor)
{
    if (const auto* image = std::get_if<ImageSource>(&descriptor.source))
    {
        return image->path;
    }
    if (const auto* video = std::get_if<VideoSource>(&descriptor.source))
    {
        return video->path;
    }
    return {};
}
}  // namespace

/**
 * @brief 来源判定测试夹具。
 */
class BackdropResolverTest : public QObject
{
    Q_OBJECT

private slots:
    void custom_existing_winsOverEverything();
    void custom_missing_fallsThrough();
    void custom_missing_fallsThroughToWe();
    void systemPreference_ignoresWallpaperEngine();
    void invalidPreference_fallsBackToSystem();
    void we_video_returnsVideoSource();
    void we_scenePkg_returnsSceneWithPkg();
    void we_looseScene_returnsSceneWithoutPkg();
    void we_imageFile_returnsImageSource();
    void we_monitorIndex_selectsMatchingMonitor();
    void we_unknownMonitor_fallsBackToMonitor0();
    void we_web_skippedToSystem();
    void we_application_skippedToSystem();
    void we_videoFileMissing_skipped();
    void we_notRunning_skipped();
    void we_notInstalled_skipped();
    void we_configMissingOrBroken_skipped();
    void we_projectMissing_skipped();
    void system_missingFile_returnsNullopt();
    void nothing_returnsNullopt();
    void emptyProbes_returnsNulloptWithoutCrash();
    void diagnostics_nullptr_isAllowed();
};

void BackdropResolverTest::custom_existing_winsOverEverything()
{
    FakeEnvironment env;
    env.addFile(QStringLiteral("D:/bg.png"));
    env.setConfig(kProjectDir + QStringLiteral("/a.mp4"));
    env.addFile(kProjectDir + QStringLiteral("/a.mp4"));
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"video","file":"a.mp4"})");
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    BackdropRequest request;
    request.preference = BackdropPreference::CustomImage;
    request.customPath = QStringLiteral("D:/bg.png");
    QString diagnostics;
    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(request, env.probes(), &diagnostics);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::Custom);
    QVERIFY(std::holds_alternative<ImageSource>(result->source));
    QCOMPARE(pathOf(*result), QStringLiteral("D:/bg.png"));
    QVERIFY(result->monitorKey.isEmpty());
    QVERIFY(!diagnostics.isEmpty());
}

void BackdropResolverTest::custom_missing_fallsThrough()
{
    FakeEnvironment env;
    env.running = false;
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    BackdropRequest request;
    request.preference = BackdropPreference::CustomImage;
    request.customPath = QStringLiteral("D:/gone.png");
    QString diagnostics;
    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(request, env.probes(), &diagnostics);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::System);
    QCOMPARE(pathOf(*result), QStringLiteral("C:/sys.jpg"));
    // 逐级都有说明：自定义、WE、系统
    QVERIFY(diagnostics.count(QLatin1Char('\n')) >= 2);
}

void BackdropResolverTest::custom_missing_fallsThroughToWe()
{
    FakeEnvironment env;
    const QString video = kProjectDir + QStringLiteral("/a.mp4");
    env.setConfig(video);
    env.addFile(video);
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"video","file":"a.mp4"})");
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    BackdropRequest request;
    request.preference = BackdropPreference::CustomImage;
    request.customPath = QStringLiteral("D:/gone.png");
    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(request, env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::WallpaperEngine);
    QCOMPARE(pathOf(*result), video);
}

void BackdropResolverTest::systemPreference_ignoresWallpaperEngine()
{
    FakeEnvironment env;
    const QString video = kProjectDir + QStringLiteral("/a.mp4");
    env.setConfig(video);
    env.addFile(video);
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"video","file":"a.mp4"})");
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    BackdropRequest request;
    request.preference = BackdropPreference::SystemWallpaper;
    QString diagnostics;
    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(request, env.probes(), &diagnostics);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::System);
    QCOMPARE(pathOf(*result), QStringLiteral("C:/sys.jpg"));
    QVERIFY(!diagnostics.contains(QStringLiteral("Wallpaper Engine：")));
}

void BackdropResolverTest::invalidPreference_fallsBackToSystem()
{
    FakeEnvironment env;
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    BackdropRequest request;
    request.preference = static_cast<BackdropPreference>(99);
    QString diagnostics;
    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(request, env.probes(), &diagnostics);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::System);
    QVERIFY(diagnostics.contains(QStringLiteral("偏好值无效")));
}

void BackdropResolverTest::we_video_returnsVideoSource()
{
    FakeEnvironment env;
    const QString video = kProjectDir + QStringLiteral("/草神白4k桌面版.mp4");
    env.setConfig(video);
    env.addFile(video);
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                QStringLiteral(R"({"type":"video","file":"草神白4k桌面版.mp4"})").toUtf8());

    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(weRequest(), env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::WallpaperEngine);
    QVERIFY(std::holds_alternative<VideoSource>(result->source));
    QCOMPARE(pathOf(*result), video);
    QCOMPARE(result->monitorKey, QStringLiteral("Monitor0"));
}

void BackdropResolverTest::we_scenePkg_returnsSceneWithPkg()
{
    FakeEnvironment env;
    env.setConfig(kProjectDir + QStringLiteral("/scene.pkg"));
    env.addFile(kProjectDir + QStringLiteral("/scene.pkg"));
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"scene","file":"scene.json"})");

    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(weRequest(), env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::WallpaperEngine);
    const auto* scene = std::get_if<SceneSource>(&result->source);
    QVERIFY(scene != nullptr);
    QCOMPARE(scene->projectDir, kProjectDir);
    QCOMPARE(scene->pkgPath, kProjectDir + QStringLiteral("/scene.pkg"));
    QCOMPARE(scene->weAssetsDir, kInstallDir + QStringLiteral("/assets"));
}

void BackdropResolverTest::we_looseScene_returnsSceneWithoutPkg()
{
    FakeEnvironment env;
    env.setConfig(kProjectDir + QStringLiteral("/scene.json"));
    env.addFile(kProjectDir + QStringLiteral("/scene.json"));
    // type 缺失：按扩展名推断成 scene
    env.addFile(kProjectDir + QStringLiteral("/project.json"), R"({"file":"scene.json"})");

    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(weRequest(), env.probes(), nullptr);
    QVERIFY(result.has_value());
    const auto* scene = std::get_if<SceneSource>(&result->source);
    QVERIFY(scene != nullptr);
    QCOMPARE(scene->projectDir, kProjectDir);
    QVERIFY(scene->pkgPath.isEmpty());
}

void BackdropResolverTest::we_imageFile_returnsImageSource()
{
    FakeEnvironment env;
    const QString image = kProjectDir + QStringLiteral("/Wall.JPG");
    env.setConfig(image);
    env.addFile(image);

    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(weRequest(), env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::WallpaperEngine);
    QVERIFY(std::holds_alternative<ImageSource>(result->source));
    QCOMPARE(pathOf(*result), image);
}

void BackdropResolverTest::we_monitorIndex_selectsMatchingMonitor()
{
    FakeEnvironment env;
    const QString second = QStringLiteral("E:/ws/431960/456/b.mp4");
    env.setConfig(kProjectDir + QStringLiteral("/a.mp4"), second);
    env.addFile(second);
    env.addFile(QStringLiteral("E:/ws/431960/456/project.json"),
                R"({"type":"video","file":"b.mp4"})");

    BackdropRequest request;
    request.preference = BackdropPreference::WallpaperEngine;
    request.monitorIndex = 1;
    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(request, env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->monitorKey, QStringLiteral("Monitor1"));
    QCOMPARE(pathOf(*result), second);
}

void BackdropResolverTest::we_unknownMonitor_fallsBackToMonitor0()
{
    FakeEnvironment env;
    const QString video = kProjectDir + QStringLiteral("/a.mp4");
    env.setConfig(video);
    env.addFile(video);
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"video","file":"a.mp4"})");

    BackdropRequest request;
    request.preference = BackdropPreference::WallpaperEngine;
    request.monitorIndex = 3;
    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(request, env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->monitorKey, QStringLiteral("Monitor0"));
}

void BackdropResolverTest::we_web_skippedToSystem()
{
    FakeEnvironment env;
    env.setConfig(kProjectDir + QStringLiteral("/index.html"));
    env.addFile(kProjectDir + QStringLiteral("/index.html"));
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"web","file":"index.html"})");
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(weRequest(), env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::System);
}

void BackdropResolverTest::we_application_skippedToSystem()
{
    FakeEnvironment env;
    env.setConfig(kProjectDir + QStringLiteral("/app.exe"));
    env.addFile(kProjectDir + QStringLiteral("/app.exe"));
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"application","file":"app.exe"})");
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(weRequest(), env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::System);
}

void BackdropResolverTest::we_videoFileMissing_skipped()
{
    FakeEnvironment env;
    env.setConfig(kProjectDir + QStringLiteral("/a.mp4"));
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"video","file":"a.mp4"})");
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(weRequest(), env.probes(), nullptr);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::System);

    // 图片型选中项文件不存在同样跳过
    FakeEnvironment imageEnv;
    imageEnv.setConfig(kProjectDir + QStringLiteral("/gone.png"));
    QVERIFY(!resolveBackdrop(weRequest(), imageEnv.probes(), nullptr).has_value());
}

void BackdropResolverTest::we_notRunning_skipped()
{
    FakeEnvironment env;
    env.running = false;
    const QString video = kProjectDir + QStringLiteral("/a.mp4");
    env.setConfig(video);
    env.addFile(video);
    env.addFile(kProjectDir + QStringLiteral("/project.json"),
                R"({"type":"video","file":"a.mp4"})");

    QString diagnostics;
    QVERIFY(!resolveBackdrop(weRequest(), env.probes(), &diagnostics).has_value());
    QVERIFY(diagnostics.contains(QStringLiteral("未运行")));
}

void BackdropResolverTest::we_notInstalled_skipped()
{
    FakeEnvironment env;
    env.installDir.clear();
    env.systemWallpaper = QStringLiteral("C:/sys.jpg");
    env.addFile(env.systemWallpaper);

    QString diagnostics;
    const std::optional<WallpaperDescriptor> result =
        resolveBackdrop(weRequest(), env.probes(), &diagnostics);
    QVERIFY(result.has_value());
    QCOMPARE(result->origin, WallpaperOrigin::System);
    QVERIFY(diagnostics.contains(QStringLiteral("未安装")));
}

void BackdropResolverTest::we_configMissingOrBroken_skipped()
{
    FakeEnvironment missing;
    QVERIFY(!resolveBackdrop(weRequest(), missing.probes(), nullptr).has_value());

    FakeEnvironment broken;
    broken.addFile(kInstallDir + QStringLiteral("/config.json"), "{\"me\": [");
    QVERIFY(!resolveBackdrop(weRequest(), broken.probes(), nullptr).has_value());
}

void BackdropResolverTest::we_projectMissing_skipped()
{
    FakeEnvironment env;
    env.setConfig(kProjectDir + QStringLiteral("/scene.pkg"));
    env.addFile(kProjectDir + QStringLiteral("/scene.pkg"));
    QVERIFY(!resolveBackdrop(weRequest(), env.probes(), nullptr).has_value());

    // project.json 损坏
    env.addFile(kProjectDir + QStringLiteral("/project.json"), "not json");
    QVERIFY(!resolveBackdrop(weRequest(), env.probes(), nullptr).has_value());
}

void BackdropResolverTest::system_missingFile_returnsNullopt()
{
    FakeEnvironment env;
    env.running = false;
    env.systemWallpaper = QStringLiteral("C:/deleted.jpg");
    QVERIFY(!resolveBackdrop(weRequest(), env.probes(), nullptr).has_value());
}

void BackdropResolverTest::nothing_returnsNullopt()
{
    FakeEnvironment env;
    env.installDir.clear();
    QString diagnostics;
    QVERIFY(!resolveBackdrop(weRequest(), env.probes(), &diagnostics).has_value());
    QVERIFY(!diagnostics.isEmpty());
}

void BackdropResolverTest::emptyProbes_returnsNulloptWithoutCrash()
{
    BackdropRequest request;
    request.preference = BackdropPreference::CustomImage;
    request.customPath = QStringLiteral("D:/bg.png");
    QString diagnostics;
    // 全部函数对象缺失：按不可用处理，不调用空 std::function
    QVERIFY(!resolveBackdrop(request, BackdropProbes{}, &diagnostics).has_value());
    QVERIFY(!diagnostics.isEmpty());
}

void BackdropResolverTest::diagnostics_nullptr_isAllowed()
{
    FakeEnvironment env;
    env.addFile(QStringLiteral("D:/bg.png"));
    BackdropRequest request;
    request.preference = BackdropPreference::CustomImage;
    request.customPath = QStringLiteral("D:/bg.png");
    QVERIFY(resolveBackdrop(request, env.probes(), nullptr).has_value());
}

QTEST_GUILESS_MAIN(BackdropResolverTest)

#include "tst_backdropresolver.moc"
