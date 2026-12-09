/**
 * @file   tst_backdropplayer.cpp
 * @brief  背景播放器的单元测试：工厂分派、静态图片播放器出帧、远程播放器的控制流与失败路径。
 *
 * @details
 * 远程播放器用进程内的假链路（`FakeHostLink`）驱动，不拉起真实辅助进程：
 * - 假链路记录播放器发出的每条请求，用例按需发 ready / gaveUp / firstFrame / hostError /
 *   requestFailed；
 * - 帧数据由用例按 `wallpaper.open` 下发的 surface 用 `ipc::SharedFrameWriter` 写入，
 *   验证「下发的共享内存描述」与「播放器读到的帧」是同一块映射。
 */
#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QTemporaryDir>
#include <QTest>
#include <QtGlobal>
#include <memory>
#include <optional>
#include <utility>

#include "ipc/SharedFrameBuffer.hpp"
#include "wallpaper/client/BackdropPlayerFactory.hpp"
#include "wallpaper/client/RemoteBackdropPlayer.hpp"
#include "wallpaper/client/StaticImagePlayer.hpp"
#include "wallpaper/client/WallpaperHostLink.hpp"
#include "wallpaper/client/WallpaperIpc.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"

using namespace my_dock::wallpaper;

namespace
{
/// 等待异步解码的超时（毫秒）：首次解码要加载图像格式插件，冷启动时可能超过数秒。
constexpr qint32 kWaitMs = 15000;

/**
 * @brief 一条记录下来的请求。
 */
struct RecordedRequest
{
    WallpaperMethod method{WallpaperMethod::Close};  ///< 方法
    QJsonObject params;                              ///< 参数
};

/**
 * @brief 进程内的假辅助进程链路。
 */
class FakeHostLink final : public WallpaperHostLink
{
    Q_OBJECT

public:
    /// @brief 懒启动：计数；`failOnStart` 时同步进入终态并发 gaveUp。
    void ensureStarted() override
    {
        ++startCount;
        if (failOnStart)
        {
            givenUp = true;
            error = QStringLiteral("找不到壁纸辅助进程");
            emit gaveUp(error);
        }
    }

    /// @brief 是否已就绪。
    bool isReady() const override
    {
        return readyFlag;
    }

    /// @brief 是否已放弃。
    bool hasGivenUp() const override
    {
        return givenUp;
    }

    /// @brief 放弃原因。
    QString lastError() const override
    {
        return error;
    }

    /**
     * @brief 记录请求。
     * @param method 方法。
     * @param params 参数。
     */
    void sendRequest(WallpaperMethod method, const QJsonObject& params) override
    {
        requests.append(RecordedRequest{method, params});
    }

    /// @brief 模拟握手完成。
    void becomeReady()
    {
        readyFlag = true;
        emit ready();
    }

    /**
     * @brief 模拟进入终态。
     * @param reason 原因。
     */
    void giveUp(const QString& reason)
    {
        readyFlag = false;
        givenUp = true;
        error = reason;
        emit gaveUp(reason);
    }

    /**
     * @brief 统计某个方法被请求的次数。
     * @param method 方法。
     * @return 次数。
     */
    qint32 countOf(WallpaperMethod method) const
    {
        qint32 count = 0;
        for (const RecordedRequest& request : requests)
        {
            count += request.method == method ? 1 : 0;
        }
        return count;
    }

    /**
     * @brief 取最近一次某个方法的参数。
     * @param method 方法。
     * @return 参数；没有返回空对象。
     */
    QJsonObject lastParams(WallpaperMethod method) const
    {
        for (qsizetype index = requests.size() - 1; index >= 0; --index)
        {
            if (requests.at(index).method == method)
            {
                return requests.at(index).params;
            }
        }
        return {};
    }

    QList<RecordedRequest> requests;  ///< 收到的请求
    qint32 startCount{0};             ///< ensureStarted 调用次数
    bool readyFlag{false};            ///< 是否就绪
    bool givenUp{false};              ///< 是否已放弃
    bool failOnStart{false};          ///< ensureStarted 时直接放弃
    QString error;                    ///< 放弃原因
};

/**
 * @brief 构造视频描述。
 * @return 指向不存在文件的视频描述（假链路不读文件）。
 */
WallpaperDescriptor videoDescriptor()
{
    WallpaperDescriptor descriptor;
    descriptor.source = VideoSource{QStringLiteral("C:/my_dock_test/missing.mp4")};
    descriptor.origin = WallpaperOrigin::WallpaperEngine;
    descriptor.monitorKey = QStringLiteral("Monitor0");
    return descriptor;
}

/**
 * @brief 构造播放参数。
 * @param width 逻辑宽。
 * @param height 逻辑高。
 * @param blur 模糊强度。
 * @return 像素比 1 的播放参数。
 */
PlaybackSpec makeSpec(qint32 width, qint32 height, qint32 blur = 0)
{
    PlaybackSpec spec;
    spec.logicalSize = QSize(width, height);
    spec.devicePixelRatio = 1.0;
    spec.blur = blur;
    return spec;
}

/**
 * @brief 从请求参数里解出共享内存描述。
 * @param params 请求参数。
 * @return 描述；解码失败返回 `nullopt`。
 */
std::optional<SurfaceInfo> surfaceOf(const QJsonObject& params)
{
    SurfaceInfo surface;
    QString error;
    if (!decodeSurfaceInfo(params.value(kParamSurface).toObject(), &surface, &error))
    {
        return std::nullopt;
    }
    return surface;
}

/**
 * @brief 轮询播放器直到拿到一帧。
 * @param player 播放器。
 * @return 帧；超时返回 `nullopt`。
 */
std::optional<QImage> waitFrame(BackdropPlayer& player)
{
    std::optional<QImage> frame;
    // 超时与否由返回的 frame 是否有值表达，qWaitFor 自身的结果不需要
    static_cast<void>(QTest::qWaitFor(
        [&]()
        {
            frame = player.takeFrame();
            return frame.has_value();
        },
        kWaitMs));
    return frame;
}
}  // namespace

/**
 * @brief 播放器用例。
 */
class BackdropPlayerTest : public QObject
{
    Q_OBJECT

private slots:
    void factory_dispatchesBySourceKind();
    void staticPlayer_producesOneFrame();
    void staticPlayer_blurShrinksFrame();
    void staticPlayer_missingFileFails();
    void remote_lazyStartAndOpenOnReady();
    void remote_framesArriveThroughSharedMemory();
    void remote_firstFrameUpdatesAnimated();
    void remote_gaveUpFails();
    void remote_givenUpBeforeStartFails();
    void remote_missingExecutableFailsSynchronously();
    void remote_fatalErrorFailsNonFatalDoesNot();
    void remote_openRejectedFailsTransportErrorDoesNot();
    void remote_updateSpecRebuildsSurfaceOnlyWhenSizeChanges();
    void remote_pauseBeforeReadyIsReplayed();
    void remote_restartReopensWithNewSurface();
    void remote_destructorSendsClose();
};

void BackdropPlayerTest::factory_dispatchesBySourceKind()
{
    FakeHostLink link;

    WallpaperDescriptor image;
    image.source = ImageSource{QStringLiteral("C:/my_dock_test/a.png")};
    BackdropPlayerPtr imagePlayer = createBackdropPlayer(image, &link);
    QVERIFY(dynamic_cast<StaticImagePlayer*>(imagePlayer.get()) != nullptr);
    // 静态图片不需要链路
    QVERIFY(dynamic_cast<StaticImagePlayer*>(createBackdropPlayer(image, nullptr).get()) !=
            nullptr);

    BackdropPlayerPtr videoPlayer = createBackdropPlayer(videoDescriptor(), &link);
    QVERIFY(dynamic_cast<RemoteBackdropPlayer*>(videoPlayer.get()) != nullptr);

    WallpaperDescriptor scene;
    scene.source = SceneSource{QStringLiteral("C:/my_dock_test/scene"), QString(), QString()};
    BackdropPlayerPtr scenePlayer = createBackdropPlayer(scene, &link);
    QVERIFY(dynamic_cast<RemoteBackdropPlayer*>(scenePlayer.get()) != nullptr);

    // 动态来源没有链路时不建播放器，调用方回退
    QVERIFY(createBackdropPlayer(videoDescriptor(), nullptr) == nullptr);
    QCOMPARE(link.startCount, 0);
}

void BackdropPlayerTest::staticPlayer_producesOneFrame()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("red.png"));
    QImage source(64, 48, QImage::Format_ARGB32);
    source.fill(QColor(200, 30, 40));
    QVERIFY(source.save(path));

    StaticImagePlayer player(path);
    QString error;
    QVERIFY2(player.start(makeSpec(32, 24), &error), qPrintable(error));
    const std::optional<QImage> frame = waitFrame(player);
    QVERIFY(frame.has_value());
    QCOMPARE(frame->size(), QSize(32, 24));
    QCOMPARE(frame->format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(QColor(frame->pixel(16, 12)), QColor(200, 30, 40));
    QVERIFY(!player.isAnimated());
    QVERIFY(!player.hasFailed(nullptr));
    // 每次解码只交出一次
    QVERIFY(!player.takeFrame().has_value());
    // 尺寸没变的 updateSpec 不重新解码
    player.updateSpec(makeSpec(32, 24));
    QTest::qWait(50);
    QVERIFY(!player.takeFrame().has_value());
}

void BackdropPlayerTest::staticPlayer_blurShrinksFrame()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("blue.png"));
    QImage source(64, 64, QImage::Format_ARGB32);
    source.fill(QColor(20, 40, 220));
    QVERIFY(source.save(path));

    StaticImagePlayer player(path);
    QVERIFY(player.start(makeSpec(640, 480), nullptr));
    QVERIFY(waitFrame(player).has_value());

    // 模糊 100：降采样到 1/16，帧尺寸与 backdropFrameSize 一致
    const PlaybackSpec blurred = makeSpec(640, 480, 100);
    player.updateSpec(blurred);
    const std::optional<QImage> frame = waitFrame(player);
    QVERIFY(frame.has_value());
    QCOMPARE(frame->size(), backdropFrameSize(blurred));
    QCOMPARE(frame->size(), QSize(40, 30));
}

void BackdropPlayerTest::staticPlayer_missingFileFails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    StaticImagePlayer player(dir.filePath(QStringLiteral("missing.png")));
    QVERIFY(player.start(makeSpec(32, 24), nullptr));
    QVERIFY(QTest::qWaitFor(
        [&]()
        {
            return !player.takeFrame().has_value() && player.hasFailed(nullptr);
        },
        kWaitMs));
    QString error;
    QVERIFY(player.hasFailed(&error));
    QVERIFY(!error.isEmpty());

    // 空路径、空尺寸直接拒绝
    StaticImagePlayer empty{QString()};
    QVERIFY(!empty.start(makeSpec(32, 24), nullptr));
    StaticImagePlayer zero(dir.filePath(QStringLiteral("x.png")));
    QVERIFY(!zero.start(makeSpec(0, 0), nullptr));
}

void BackdropPlayerTest::remote_lazyStartAndOpenOnReady()
{
    FakeHostLink link;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    // 构造不拉起
    QCOMPARE(link.startCount, 0);

    QString error;
    QVERIFY2(player.start(makeSpec(320, 200), &error), qPrintable(error));
    QCOMPARE(link.startCount, 1);
    QVERIFY(link.requests.isEmpty());
    // 视频在首帧之前按预期值报告动态
    QVERIFY(player.isAnimated());

    link.becomeReady();
    QCOMPARE(link.countOf(WallpaperMethod::Open), 1);
    const QJsonObject params = link.lastParams(WallpaperMethod::Open);

    WallpaperDescriptor descriptor;
    QVERIFY(decodeDescriptor(params.value(kParamDescriptor).toObject(), &descriptor, &error));
    QVERIFY(std::holds_alternative<VideoSource>(descriptor.source));

    const std::optional<SurfaceInfo> surface = surfaceOf(params);
    QVERIFY(surface.has_value());
    QCOMPARE(surface->frameSize, backdropFrameSize(makeSpec(320, 200)));
    QCOMPARE(surface->generation, 1U);
    QVERIFY(surface->mappingName.startsWith(QStringLiteral("Local\\my_dock-wallpaper-fb-")));
    // 每次生成的映射名不同
    QVERIFY(randomSharedFrameMappingName() != randomSharedFrameMappingName());
}

void BackdropPlayerTest::remote_framesArriveThroughSharedMemory()
{
    FakeHostLink link;
    link.readyFlag = true;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QVERIFY(player.start(makeSpec(64, 48), nullptr));
    // 链路已就绪：start 直接 open，不再拉起
    QCOMPARE(link.startCount, 0);
    QCOMPARE(link.countOf(WallpaperMethod::Open), 1);
    QVERIFY(!player.takeFrame().has_value());

    const std::optional<SurfaceInfo> surface = surfaceOf(link.lastParams(WallpaperMethod::Open));
    QVERIFY(surface.has_value());
    QString error;
    std::optional<my_dock::ipc::SharedFrameWriter> writer = my_dock::ipc::SharedFrameWriter::open(
        surface->mappingName, surface->frameSize, surface->generation, &error);
    QVERIFY2(writer.has_value(), qPrintable(error));

    QImage frame(surface->frameSize, QImage::Format_ARGB32_Premultiplied);
    frame.fill(QColor(10, 200, 30));
    QVERIFY(writer->publish(frame));
    const std::optional<QImage> taken = player.takeFrame();
    QVERIFY(taken.has_value());
    QCOMPARE(taken->size(), QSize(64, 48));
    QCOMPARE(QColor(taken->pixel(3, 3)), QColor(10, 200, 30));
    QVERIFY(!player.takeFrame().has_value());
}

void BackdropPlayerTest::remote_firstFrameUpdatesAnimated()
{
    FakeHostLink link;
    WallpaperDescriptor scene;
    scene.source = SceneSource{QStringLiteral("C:/my_dock_test/scene"), QString(), QString()};
    RemoteBackdropPlayer player(scene, &link);
    QVERIFY(player.start(makeSpec(64, 48), nullptr));
    // 场景在首帧之前按静态预估
    QVERIFY(!player.isAnimated());
    link.becomeReady();
    emit link.firstFrame(true, QStringLiteral("vulkan"));
    QVERIFY(player.isAnimated());
    emit link.firstFrame(false, QStringLiteral("vulkan"));
    QVERIFY(!player.isAnimated());
}

void BackdropPlayerTest::remote_gaveUpFails()
{
    FakeHostLink link;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QVERIFY(player.start(makeSpec(64, 48), nullptr));
    link.becomeReady();
    QVERIFY(!player.hasFailed(nullptr));

    link.giveUp(QStringLiteral("壁纸辅助进程反复崩溃，已停止重启"));
    QString error;
    QVERIFY(player.hasFailed(&error));
    QCOMPARE(error, QStringLiteral("壁纸辅助进程反复崩溃，已停止重启"));
    QVERIFY(!player.takeFrame().has_value());
    // 失败后再更新参数、暂停恢复都不发请求
    const qsizetype before = link.requests.size();
    player.updateSpec(makeSpec(80, 60));
    player.pause();
    player.resume();
    QCOMPARE(link.requests.size(), before);
}

void BackdropPlayerTest::remote_givenUpBeforeStartFails()
{
    FakeHostLink link;
    link.givenUp = true;
    link.error = QStringLiteral("已停止重启");
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QString error;
    QVERIFY(!player.start(makeSpec(64, 48), &error));
    QCOMPARE(error, QStringLiteral("已停止重启"));
    QCOMPARE(link.startCount, 0);

    // 帧尺寸无效直接拒绝
    FakeHostLink healthy;
    RemoteBackdropPlayer invalid(videoDescriptor(), &healthy);
    QVERIFY(!invalid.start(makeSpec(0, 0), nullptr));
    QCOMPARE(healthy.startCount, 0);
}

void BackdropPlayerTest::remote_missingExecutableFailsSynchronously()
{
    FakeHostLink link;
    link.failOnStart = true;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QVERIFY(!player.start(makeSpec(64, 48), nullptr));
    QString error;
    QVERIFY(player.hasFailed(&error));
    QCOMPARE(error, QStringLiteral("找不到壁纸辅助进程"));
}

void BackdropPlayerTest::remote_fatalErrorFailsNonFatalDoesNot()
{
    FakeHostLink link;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QVERIFY(player.start(makeSpec(64, 48), nullptr));
    link.becomeReady();

    emit link.hostError(QStringLiteral("decode_failed"), QStringLiteral("坏帧"), false);
    QVERIFY(!player.hasFailed(nullptr));
    emit link.hostError(QStringLiteral("source_unavailable"), QStringLiteral("文件不存在"), true);
    QString error;
    QVERIFY(player.hasFailed(&error));
    QVERIFY(error.contains(QStringLiteral("source_unavailable")));
}

void BackdropPlayerTest::remote_openRejectedFailsTransportErrorDoesNot()
{
    FakeHostLink link;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QVERIFY(player.start(makeSpec(64, 48), nullptr));
    link.becomeReady();

    const QString open = wallpaperMethodName(WallpaperMethod::Open);
    // 传输类失败交给监督者重启，重启后会重发 open
    emit link.requestFailed(open, QStringLiteral("timeout"), QStringLiteral("超时"));
    emit link.requestFailed(open, QStringLiteral("disconnected"), QStringLiteral("断开"));
    QVERIFY(!player.hasFailed(nullptr));
    // 非关键方法被拒也不判失败
    emit link.requestFailed(wallpaperMethodName(WallpaperMethod::Pause), QStringLiteral("internal"),
                            QStringLiteral("x"));
    QVERIFY(!player.hasFailed(nullptr));
    // open 被对端拒绝：回退
    emit link.requestFailed(open, QStringLiteral("invalid_params"), QStringLiteral("尺寸不符"));
    QVERIFY(player.hasFailed(nullptr));
}

void BackdropPlayerTest::remote_updateSpecRebuildsSurfaceOnlyWhenSizeChanges()
{
    FakeHostLink link;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QVERIFY(player.start(makeSpec(640, 480), nullptr));
    link.becomeReady();
    const std::optional<SurfaceInfo> first = surfaceOf(link.lastParams(WallpaperMethod::Open));
    QVERIFY(first.has_value());

    // 只改帧率：尺寸不变，沿用同一块映射
    PlaybackSpec fps = makeSpec(640, 480);
    fps.maxFps = 15;
    player.updateSpec(fps);
    QCOMPARE(link.countOf(WallpaperMethod::UpdateSpec), 1);
    std::optional<SurfaceInfo> same = surfaceOf(link.lastParams(WallpaperMethod::UpdateSpec));
    QVERIFY(same.has_value());
    QCOMPARE(same->generation, first->generation);
    QCOMPARE(same->mappingName, first->mappingName);

    // 改模糊：帧尺寸变小，重建映射、generation 加一
    player.updateSpec(makeSpec(640, 480, 100));
    QCOMPARE(link.countOf(WallpaperMethod::UpdateSpec), 2);
    std::optional<SurfaceInfo> rebuilt = surfaceOf(link.lastParams(WallpaperMethod::UpdateSpec));
    QVERIFY(rebuilt.has_value());
    QCOMPARE(rebuilt->generation, first->generation + 1U);
    QVERIFY(rebuilt->mappingName != first->mappingName);
    QCOMPARE(rebuilt->frameSize, QSize(40, 30));

    // 旧映射已释放：按旧描述打不开
    QVERIFY(!my_dock::ipc::SharedFrameWriter::open(first->mappingName, first->frameSize,
                                                   first->generation, nullptr)
                 .has_value());
}

void BackdropPlayerTest::remote_pauseBeforeReadyIsReplayed()
{
    FakeHostLink link;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QVERIFY(player.start(makeSpec(64, 48), nullptr));
    player.pause();
    QVERIFY(link.requests.isEmpty());

    link.becomeReady();
    QCOMPARE(link.requests.size(), 2);
    QCOMPARE(link.requests.at(0).method, WallpaperMethod::Open);
    QCOMPARE(link.requests.at(1).method, WallpaperMethod::Pause);

    player.resume();
    QCOMPARE(link.requests.last().method, WallpaperMethod::Resume);
    // 重复 resume 不重复发
    player.resume();
    QCOMPARE(link.countOf(WallpaperMethod::Resume), 1);
}

void BackdropPlayerTest::remote_restartReopensWithNewSurface()
{
    FakeHostLink link;
    RemoteBackdropPlayer player(videoDescriptor(), &link);
    QVERIFY(player.start(makeSpec(64, 48), nullptr));
    link.becomeReady();
    const std::optional<SurfaceInfo> first = surfaceOf(link.lastParams(WallpaperMethod::Open));

    // 辅助进程崩溃重启后再次握手：换一块新映射重新 open
    link.readyFlag = false;
    link.becomeReady();
    QCOMPARE(link.countOf(WallpaperMethod::Open), 2);
    const std::optional<SurfaceInfo> second = surfaceOf(link.lastParams(WallpaperMethod::Open));
    QVERIFY(first.has_value() && second.has_value());
    QCOMPARE(second->generation, first->generation + 1U);
    QVERIFY(second->mappingName != first->mappingName);
    QVERIFY(!player.hasFailed(nullptr));
}

void BackdropPlayerTest::remote_destructorSendsClose()
{
    FakeHostLink link;
    {
        RemoteBackdropPlayer player(videoDescriptor(), &link);
        QVERIFY(player.start(makeSpec(64, 48), nullptr));
        link.becomeReady();
    }
    QCOMPARE(link.requests.last().method, WallpaperMethod::Close);
    // 播放器析构后链路信号不再回调到已销毁的对象
    link.becomeReady();
    emit link.hostError(QStringLiteral("internal"), QString(), true);
    QCOMPARE(link.countOf(WallpaperMethod::Open), 1);
}

QTEST_GUILESS_MAIN(BackdropPlayerTest)
#include "tst_backdropplayer.moc"
