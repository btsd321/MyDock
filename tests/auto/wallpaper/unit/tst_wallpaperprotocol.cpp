/**
 * @file   tst_wallpaperprotocol.cpp
 * @brief  壁纸控制协议编解码的单元测试：方法名、错误码、描述符 / 播放参数 / 共享内存描述。
 *
 * @details 每种结构都做编码 → 解码往返，再逐项构造非法输入（缺字段、类型错、越界、
 *          带小数的整数、超长字符串、不认识的枚举值），确认解码返回 false 并写 error。
 */
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QTest>
#include <variant>

#include "wallpaper/client/WallpaperIpc.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"

using namespace my_dock::wallpaper;

/**
 * @brief 协议编解码测试夹具。
 */
class WallpaperProtocolTest : public QObject
{
    Q_OBJECT

private slots:
    void methodName_roundTripsAllMethods();
    void methodName_unknownRejected();
    void errorCode_keysAreStable();
    void descriptor_imageRoundTrips();
    void descriptor_videoRoundTrips();
    void descriptor_sceneRoundTrips();
    void descriptor_invalidInputRejected();
    void descriptor_nullOutputRejected();
    void spec_roundTrips();
    void spec_optionalFieldsDefaultAndClamp();
    void spec_invalidInputRejected();
    void spec_displayRefreshHzOptionalAndTolerant();
    void spec_presentModeOptionalAndTolerant();
    void texturePayload_roundTripsAndRejectsBadInput();
    void surface_roundTrips();
    void surface_invalidInputRejected();
};

void WallpaperProtocolTest::methodName_roundTripsAllMethods()
{
    const QList<WallpaperMethod> methods = {
        WallpaperMethod::Open,       WallpaperMethod::TextureHandles, WallpaperMethod::FrameTexture,
        WallpaperMethod::UpdateSpec, WallpaperMethod::Pause,          WallpaperMethod::Resume,
        WallpaperMethod::Close,      WallpaperMethod::FirstFrame,     WallpaperMethod::Error,
        WallpaperMethod::FrameReady};
    // 清单必须覆盖到 Count 之前的每一个值：追加枚举却忘了加进清单，这个断言会先失败，
    // 而不是等到线上一端认不出新方法（`wallpaper.frameReady` 就曾因此被静默丢弃）
    QCOMPARE(methods.size(), static_cast<qint32>(WallpaperMethod::Count));
    for (const WallpaperMethod method : methods)
    {
        WallpaperMethod parsed = WallpaperMethod::Open;
        QVERIFY(wallpaperMethodFromName(wallpaperMethodName(method), &parsed));
        QCOMPARE(parsed, method);
    }
    QVERIFY(wallpaperMethodFromName(QStringLiteral("wallpaper.frameReady"), nullptr));
    QVERIFY(wallpaperMethodFromName(QStringLiteral("wallpaper.open"), nullptr));
}

void WallpaperProtocolTest::methodName_unknownRejected()
{
    WallpaperMethod parsed = WallpaperMethod::Pause;
    QVERIFY(!wallpaperMethodFromName(QStringLiteral("wallpaper.OPEN"), &parsed));
    QVERIFY(!wallpaperMethodFromName(QString(), &parsed));
    QVERIFY(!wallpaperMethodFromName(QStringLiteral("host.ping"), &parsed));
    // 失败时不改写输出
    QCOMPARE(parsed, WallpaperMethod::Pause);
}

void WallpaperProtocolTest::errorCode_keysAreStable()
{
    QCOMPARE(wallpaperErrorCodeKey(WallpaperErrorCode::SourceUnavailable),
             QStringLiteral("source_unavailable"));
    QCOMPARE(wallpaperErrorCodeKey(WallpaperErrorCode::DecodeFailed),
             QStringLiteral("decode_failed"));
    QCOMPARE(wallpaperErrorCodeKey(WallpaperErrorCode::BackendUnavailable),
             QStringLiteral("backend_unavailable"));
    QCOMPARE(wallpaperErrorCodeKey(WallpaperErrorCode::Unsupported), QStringLiteral("unsupported"));
    QCOMPARE(wallpaperErrorCodeKey(WallpaperErrorCode::SurfaceInvalid),
             QStringLiteral("surface_invalid"));
}

void WallpaperProtocolTest::descriptor_imageRoundTrips()
{
    WallpaperDescriptor descriptor;
    descriptor.source = ImageSource{QStringLiteral("D:/背景/a.png")};
    descriptor.origin = WallpaperOrigin::Custom;
    const QJsonObject wire = encodeDescriptor(descriptor);
    QCOMPARE(wire.value(QStringLiteral("kind")).toString(), QStringLiteral("image"));

    WallpaperDescriptor decoded;
    QString error;
    QVERIFY2(decodeDescriptor(wire, &decoded, &error), qPrintable(error));
    QVERIFY(std::holds_alternative<ImageSource>(decoded.source));
    QCOMPARE(std::get<ImageSource>(decoded.source).path, QStringLiteral("D:/背景/a.png"));
    QCOMPARE(decoded.origin, WallpaperOrigin::Custom);
    QVERIFY(decoded.monitorKey.isEmpty());
}

void WallpaperProtocolTest::descriptor_videoRoundTrips()
{
    WallpaperDescriptor descriptor;
    descriptor.source = VideoSource{QStringLiteral("E:/ws/1/a.mp4")};
    descriptor.origin = WallpaperOrigin::WallpaperEngine;
    descriptor.monitorKey = QStringLiteral("Monitor1");

    WallpaperDescriptor decoded;
    QString error;
    QVERIFY2(decodeDescriptor(encodeDescriptor(descriptor), &decoded, &error), qPrintable(error));
    QVERIFY(std::holds_alternative<VideoSource>(decoded.source));
    QCOMPARE(std::get<VideoSource>(decoded.source).path, QStringLiteral("E:/ws/1/a.mp4"));
    QCOMPARE(decoded.origin, WallpaperOrigin::WallpaperEngine);
    QCOMPARE(decoded.monitorKey, QStringLiteral("Monitor1"));
}

void WallpaperProtocolTest::descriptor_sceneRoundTrips()
{
    WallpaperDescriptor descriptor;
    SceneSource scene;
    scene.projectDir = QStringLiteral("E:/ws/2");
    scene.pkgPath = QString();  // 松散目录场景
    scene.weAssetsDir = QStringLiteral("E:/we/assets");
    descriptor.source = scene;
    descriptor.origin = WallpaperOrigin::WallpaperEngine;
    descriptor.monitorKey = QStringLiteral("Monitor0");

    WallpaperDescriptor decoded;
    QString error;
    QVERIFY2(decodeDescriptor(encodeDescriptor(descriptor), &decoded, &error), qPrintable(error));
    const auto* decodedScene = std::get_if<SceneSource>(&decoded.source);
    QVERIFY(decodedScene != nullptr);
    QCOMPARE(decodedScene->projectDir, scene.projectDir);
    QVERIFY(decodedScene->pkgPath.isEmpty());
    QCOMPARE(decodedScene->weAssetsDir, scene.weAssetsDir);

    // 可选的 pkgPath / weAssetsDir 缺失也能解码
    QJsonObject minimal{{QStringLiteral("kind"), QStringLiteral("scene")},
                        {QStringLiteral("projectDir"), QStringLiteral("E:/ws/3")},
                        {QStringLiteral("origin"), QStringLiteral("wallpaper_engine")}};
    QVERIFY2(decodeDescriptor(minimal, &decoded, &error), qPrintable(error));
}

void WallpaperProtocolTest::descriptor_invalidInputRejected()
{
    WallpaperDescriptor image;
    image.source = ImageSource{QStringLiteral("C:/a.png")};
    const QJsonObject valid = encodeDescriptor(image);

    const auto expectFailure = [](const QJsonObject& object, const char* what)
    {
        WallpaperDescriptor decoded;
        decoded.monitorKey = QStringLiteral("untouched");
        QString error;
        QVERIFY2(!decodeDescriptor(object, &decoded, &error), what);
        QVERIFY2(!error.isEmpty(), what);
        // 失败时不改写输出
        QCOMPARE(decoded.monitorKey, QStringLiteral("untouched"));
    };

    QJsonObject object = valid;
    object.remove(QStringLiteral("kind"));
    expectFailure(object, "缺 kind");

    object = valid;
    object.insert(QStringLiteral("kind"), QStringLiteral("gif"));
    expectFailure(object, "不认识的 kind");

    object = valid;
    object.insert(QStringLiteral("kind"), 1);
    expectFailure(object, "kind 类型错");

    object = valid;
    object.remove(QStringLiteral("path"));
    expectFailure(object, "缺 path");

    object = valid;
    object.insert(QStringLiteral("path"), QString());
    expectFailure(object, "path 为空");

    object = valid;
    object.insert(QStringLiteral("path"), QJsonValue(true));
    expectFailure(object, "path 类型错");

    object = valid;
    object.insert(QStringLiteral("path"), QString(40000, QLatin1Char('a')));
    expectFailure(object, "path 超长");

    object = valid;
    object.remove(QStringLiteral("origin"));
    expectFailure(object, "缺 origin");

    object = valid;
    object.insert(QStringLiteral("origin"), QStringLiteral("Custom"));
    expectFailure(object, "origin 大小写变体");

    object = valid;
    object.insert(QStringLiteral("monitor"), 0);
    expectFailure(object, "monitor 类型错");

    object = valid;
    object.insert(QStringLiteral("monitor"), QString(100, QLatin1Char('M')));
    expectFailure(object, "monitor 超长");

    QJsonObject scene{{QStringLiteral("kind"), QStringLiteral("scene")},
                      {QStringLiteral("origin"), QStringLiteral("wallpaper_engine")}};
    expectFailure(scene, "scene 缺 projectDir");
    scene.insert(QStringLiteral("projectDir"), QStringLiteral("E:/ws/1"));
    scene.insert(QStringLiteral("pkgPath"), 5);
    expectFailure(scene, "scene pkgPath 类型错");

    expectFailure(QJsonObject{}, "空对象");
}

void WallpaperProtocolTest::descriptor_nullOutputRejected()
{
    QString error;
    QVERIFY(!decodeDescriptor(encodeDescriptor(WallpaperDescriptor{}), nullptr, &error));
    QVERIFY(!error.isEmpty());
    // error 为空指针也不崩
    QVERIFY(!decodeDescriptor(QJsonObject{}, nullptr, nullptr));
}

void WallpaperProtocolTest::spec_roundTrips()
{
    PlaybackSpec spec;
    spec.logicalSize = QSize(2560, 1440);
    spec.devicePixelRatio = 1.5;
    spec.blur = 40;
    spec.maxFps = 60;
    spec.backend = RenderBackendPreference::Vulkan;
    spec.audioEnabled = true;
    spec.audioVolume = 35;

    PlaybackSpec decoded;
    QString error;
    QVERIFY2(decodePlaybackSpec(encodePlaybackSpec(spec), &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.logicalSize, spec.logicalSize);
    QCOMPARE(decoded.devicePixelRatio, spec.devicePixelRatio);
    QCOMPARE(decoded.blur, spec.blur);
    QCOMPARE(decoded.maxFps, spec.maxFps);
    QCOMPARE(decoded.backend, spec.backend);
    QCOMPARE(decoded.audioEnabled, spec.audioEnabled);
    QCOMPARE(decoded.audioVolume, spec.audioVolume);
    QCOMPARE(backdropFrameSize(decoded), backdropFrameSize(spec));
}

void WallpaperProtocolTest::spec_optionalFieldsDefaultAndClamp()
{
    QJsonObject object{{QStringLiteral("width"), 800},
                       {QStringLiteral("height"), 600},
                       {QStringLiteral("dpr"), 1.0}};
    PlaybackSpec decoded;
    QString error;
    QVERIFY2(decodePlaybackSpec(object, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.blur, 0);
    QCOMPARE(decoded.maxFps, kDefaultBackdropMaxFps);
    QCOMPARE(decoded.backend, RenderBackendPreference::Auto);
    // 旧 dock 发来的 spec 没有音频字段：默认关、音量取默认值
    QVERIFY(!decoded.audioEnabled);
    QCOMPARE(decoded.audioVolume, kDefaultBackdropAudioVolume);

    // 越界数值钳制而不是失败
    object.insert(QStringLiteral("blur"), 500);
    object.insert(QStringLiteral("maxFps"), 0);
    object.insert(QStringLiteral("dpr"), 100.0);
    object.insert(QStringLiteral("backend"), QStringLiteral("metal"));
    object.insert(QStringLiteral("audio"), true);
    object.insert(QStringLiteral("volume"), 900);
    QVERIFY2(decodePlaybackSpec(object, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.blur, kMaxBackdropBlur);
    QCOMPARE(decoded.maxFps, 1);
    QVERIFY(decoded.devicePixelRatio <= 16.0);
    QCOMPARE(decoded.backend, RenderBackendPreference::Auto);
    QVERIFY(decoded.audioEnabled);
    QCOMPARE(decoded.audioVolume, kMaxBackdropAudioVolume);

    object.insert(QStringLiteral("blur"), -3);
    object.insert(QStringLiteral("maxFps"), 100000);
    object.insert(QStringLiteral("width"), 1000000);
    QVERIFY2(decodePlaybackSpec(object, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.blur, 0);
    QCOMPARE(decoded.maxFps, kMaxBackdropFps);
    QVERIFY(decoded.logicalSize.width() > 0);
}

void WallpaperProtocolTest::texturePayload_roundTripsAndRejectsBadInput()
{
    // textureHandles：尺寸 + 句柄列表往返
    const QJsonObject handles = my_dock::wallpaper::wallpaperTextureHandlesPayload(
        QSize(1920, 1080), {QStringLiteral("0x2a4"), QStringLiteral("0x2a8")});
    QSize frameSize;
    QStringList parsed;
    QVERIFY(my_dock::wallpaper::wallpaperTextureHandlesFromPayload(handles, &frameSize, &parsed));
    QCOMPARE(frameSize, QSize(1920, 1080));
    QCOMPARE(parsed.size(), 2);

    // 缺字段 / 尺寸非正 / 句柄不是字符串 / 空列表：一律拒绝
    QJsonObject broken = handles;
    broken.remove(QStringLiteral("width"));
    QVERIFY(!my_dock::wallpaper::wallpaperTextureHandlesFromPayload(broken, &frameSize, &parsed));
    broken = handles;
    broken.insert(QStringLiteral("height"), 0);
    QVERIFY(!my_dock::wallpaper::wallpaperTextureHandlesFromPayload(broken, &frameSize, &parsed));
    broken = handles;
    broken.insert(QStringLiteral("handles"), QJsonArray{1});
    QVERIFY(!my_dock::wallpaper::wallpaperTextureHandlesFromPayload(broken, &frameSize, &parsed));
    broken = handles;
    broken.insert(QStringLiteral("handles"), QJsonArray{});
    QVERIFY(!my_dock::wallpaper::wallpaperTextureHandlesFromPayload(broken, &frameSize, &parsed));

    // frameTexture：下标 + 环代号往返，负数拒绝
    qint32 index = -1;
    qint32 generation = -1;
    QVERIFY(my_dock::wallpaper::wallpaperFrameTextureFromPayload(
        my_dock::wallpaper::wallpaperFrameTexturePayload(2, 5), &index, &generation));
    QCOMPARE(index, qint32{2});
    QCOMPARE(generation, qint32{5});
    QVERIFY(!my_dock::wallpaper::wallpaperFrameTextureFromPayload(
        my_dock::wallpaper::wallpaperFrameTexturePayload(-1, 5), &index, &generation));
}

void WallpaperProtocolTest::spec_presentModeOptionalAndTolerant()
{
    PlaybackSpec base;
    base.logicalSize = QSize(2560, 1440);
    base.devicePixelRatio = 1.5;
    base.maxFps = 30;

    // 缺省：旧 dock 不发这个字段 → Pixels
    PlaybackSpec decoded;
    QString error;
    QJsonObject object = encodePlaybackSpec(base);
    object.remove(QStringLiteral("presentMode"));
    QVERIFY2(decodePlaybackSpec(object, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.presentMode, BackdropPresentMode::Pixels);

    // 往返：Window
    PlaybackSpec windowMode = base;
    windowMode.presentMode = BackdropPresentMode::Window;
    QVERIFY2(decodePlaybackSpec(encodePlaybackSpec(windowMode), &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.presentMode, BackdropPresentMode::Window);

    // 未知字符串：前向兼容，按 Pixels 处理
    QJsonObject unknown = encodePlaybackSpec(windowMode);
    unknown.insert(QStringLiteral("presentMode"), QStringLiteral("overlay"));
    QVERIFY2(decodePlaybackSpec(unknown, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.presentMode, BackdropPresentMode::Pixels);

    // 类型不符：发送端错误，整条 spec 失败（与 audio / backend 一致）
    QJsonObject wrongType = encodePlaybackSpec(windowMode);
    wrongType.insert(QStringLiteral("presentMode"), 1);
    QVERIFY(!decodePlaybackSpec(wrongType, &decoded, &error));
}

void WallpaperProtocolTest::spec_displayRefreshHzOptionalAndTolerant()
{
    // 缺失 → 未知（0）
    PlaybackSpec decoded;
    QString error;
    PlaybackSpec base;
    base.logicalSize = QSize(2560, 1440);
    base.devicePixelRatio = 1.5;
    base.maxFps = 30;
    QJsonObject object = encodePlaybackSpec(base);
    object.remove(QStringLiteral("displayRefreshHz"));
    QVERIFY2(decodePlaybackSpec(object, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.displayRefreshHz, 0.0);

    // 正常值往返
    PlaybackSpec withRefresh = base;
    withRefresh.displayRefreshHz = 119.88;
    QVERIFY2(decodePlaybackSpec(encodePlaybackSpec(withRefresh), &decoded, &error),
             qPrintable(error));
    QCOMPARE(decoded.displayRefreshHz, 119.88);

    // 类型不符 / 非正 / 超范围：按「未知」处理，不致命（它只是性能提示）
    for (const QJsonValue& bad :
         {QJsonValue(QStringLiteral("120")), QJsonValue(0.0), QJsonValue(-60.0), QJsonValue(1.0e9)})
    {
        QJsonObject tolerant = encodePlaybackSpec(withRefresh);
        tolerant.insert(QStringLiteral("displayRefreshHz"), bad);
        QVERIFY2(decodePlaybackSpec(tolerant, &decoded, &error), qPrintable(error));
        QCOMPARE(decoded.displayRefreshHz, 0.0);
    }
}

void WallpaperProtocolTest::spec_invalidInputRejected()
{
    const QJsonObject valid{{QStringLiteral("width"), 800},
                            {QStringLiteral("height"), 600},
                            {QStringLiteral("dpr"), 1.25}};

    const auto expectFailure = [](const QJsonObject& object, const char* what)
    {
        PlaybackSpec decoded;
        decoded.blur = 77;
        QString error;
        QVERIFY2(!decodePlaybackSpec(object, &decoded, &error), what);
        QVERIFY2(!error.isEmpty(), what);
        QCOMPARE(decoded.blur, 77);
    };

    QJsonObject object = valid;
    object.remove(QStringLiteral("width"));
    expectFailure(object, "缺 width");

    object = valid;
    object.insert(QStringLiteral("height"), QStringLiteral("600"));
    expectFailure(object, "height 类型错");

    object = valid;
    object.insert(QStringLiteral("width"), 0);
    expectFailure(object, "width 为 0");

    object = valid;
    object.insert(QStringLiteral("height"), -10);
    expectFailure(object, "height 为负");

    object = valid;
    object.insert(QStringLiteral("width"), 800.5);
    expectFailure(object, "width 带小数");

    object = valid;
    object.remove(QStringLiteral("dpr"));
    expectFailure(object, "缺 dpr");

    object = valid;
    object.insert(QStringLiteral("dpr"), 0.0);
    expectFailure(object, "dpr 为 0");

    object = valid;
    object.insert(QStringLiteral("dpr"), QStringLiteral("1.5"));
    expectFailure(object, "dpr 类型错");

    object = valid;
    object.insert(QStringLiteral("blur"), QJsonValue(true));
    expectFailure(object, "blur 类型错");

    object = valid;
    object.insert(QStringLiteral("maxFps"), 29.5);
    expectFailure(object, "maxFps 带小数");

    object = valid;
    object.insert(QStringLiteral("backend"), 1);
    expectFailure(object, "backend 类型错");

    object = valid;
    object.insert(QStringLiteral("audio"), QStringLiteral("true"));
    expectFailure(object, "audio 类型错");

    QString error;
    QVERIFY(!decodePlaybackSpec(valid, nullptr, &error));
    QVERIFY(!error.isEmpty());
}

void WallpaperProtocolTest::surface_roundTrips()
{
    SurfaceInfo surface;
    surface.mappingName = QStringLiteral("Local\\my_dock-wallpaper-frame-abc123");
    surface.generation = 0xFFFFFFFFU;
    surface.frameSize = QSize(3840, 2160);

    SurfaceInfo decoded;
    QString error;
    QVERIFY2(decodeSurfaceInfo(encodeSurfaceInfo(surface), &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.mappingName, surface.mappingName);
    QCOMPARE(decoded.generation, surface.generation);
    QCOMPARE(decoded.frameSize, surface.frameSize);
}

void WallpaperProtocolTest::surface_invalidInputRejected()
{
    SurfaceInfo surface;
    surface.mappingName = QStringLiteral("Local\\frame");
    surface.generation = 3;
    surface.frameSize = QSize(640, 480);
    const QJsonObject valid = encodeSurfaceInfo(surface);

    const auto expectFailure = [](const QJsonObject& object, const char* what)
    {
        SurfaceInfo decoded;
        decoded.generation = 99;
        QString error;
        QVERIFY2(!decodeSurfaceInfo(object, &decoded, &error), what);
        QVERIFY2(!error.isEmpty(), what);
        QCOMPARE(decoded.generation, 99U);
    };

    QJsonObject object = valid;
    object.remove(QStringLiteral("mapping"));
    expectFailure(object, "缺 mapping");

    object = valid;
    object.insert(QStringLiteral("mapping"), QString());
    expectFailure(object, "mapping 为空");

    object = valid;
    object.insert(QStringLiteral("mapping"), QString(300, QLatin1Char('x')));
    expectFailure(object, "mapping 超长");

    object = valid;
    object.insert(QStringLiteral("generation"), -1);
    expectFailure(object, "generation 为负");

    object = valid;
    object.insert(QStringLiteral("generation"), 4294967296.0);
    expectFailure(object, "generation 超出 quint32");

    object = valid;
    object.insert(QStringLiteral("generation"), 1.5);
    expectFailure(object, "generation 带小数");

    object = valid;
    object.insert(QStringLiteral("width"), 0);
    expectFailure(object, "width 为 0");

    object = valid;
    object.insert(QStringLiteral("height"), QStringLiteral("480"));
    expectFailure(object, "height 类型错");

    // 单边合法但总像素超过 8K 上限
    object = valid;
    object.insert(QStringLiteral("width"), 7681);
    object.insert(QStringLiteral("height"), 4320);
    expectFailure(object, "总像素超限");

    QString error;
    QVERIFY(!decodeSurfaceInfo(valid, nullptr, &error));
    QVERIFY(!error.isEmpty());
}

QTEST_GUILESS_MAIN(WallpaperProtocolTest)

#include "tst_wallpaperprotocol.moc"
