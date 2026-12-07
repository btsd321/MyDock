/**
 * @file   tst_launchpaddynamicbackdrop.cpp
 * @brief  启动台动态背景（视频 /
 * 场景）的接入用例：来源判定、首帧、回退、暂停恢复与入场期间的帧节流。
 *
 * @details
 * 不拉起壁纸辅助进程、不读本机 Wallpaper Engine 与系统壁纸：
 * - 来源判定的探测函数经 `LaunchPadWindowTestApi::setBackdropProbes()` 换成内存里的假环境，
 *   假环境里 WE 当前壁纸是一个 video 项目，系统壁纸是临时目录里的一张真实 PNG；
 * - 播放器创建函数经 `setBackdropPlayerFactory()` 注入 `FakePlayer`，用例直接往它的帧队列里
 *   塞帧、置失败，验证窗口的轮询、绘制与回退。
 */
#include <QColor>
#include <QHash>
#include <QImage>
#include <QList>
#include <QSet>
#include <QTemporaryDir>
#include <QtGlobal>
#include <memory>
#include <optional>
#include <variant>

#include <QtTest/QtTest>

#include "launcher/LaunchPadModel.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/LaunchPadWindowTestApi.hpp"
#include "wallpaper/BackdropPlayer.hpp"
#include "wallpaper/BackdropResolver.hpp"
#include "wallpaper/WallpaperTypes.hpp"

using my_dock::ui::LaunchPadWindowTestApi;

namespace
{
/// 假 WE 安装目录。
const QString kInstallDir = QStringLiteral("E:/we");
/// 假创意工坊项目目录。
const QString kProjectDir = QStringLiteral("E:/ws/431960/42");
/// 假视频主文件。
const QString kVideoPath = kProjectDir + QStringLiteral("/clip.mp4");
/// 异步等待上限（毫秒）。
constexpr qint32 kWaitMs = 5000;

/**
 * @brief 假播放器的共享状态：窗口持有播放器，用例经这份状态观察与驱动它。
 */
struct FakePlayerState
{
    qint32 created{0};         ///< 创建函数被调用的次数
    qint32 started{0};         ///< start() 次数
    qint32 paused{0};          ///< pause() 次数
    qint32 resumed{0};         ///< resume() 次数
    qint32 specUpdates{0};     ///< updateSpec() 次数
    bool refuseCreate{false};  ///< 创建函数返回空指针
    bool failed{false};        ///< hasFailed() 返回值
    QList<QImage> frames;      ///< 待取的帧（takeFrame 从头取）
    my_dock::wallpaper::BackdropPlayer::FrameReadyCallback frameReady;  ///< 帧就绪回调
    my_dock::wallpaper::BackdropPlayer::TextureHandlesCallback
        textureHandles;                                                     ///< 共享纹理句柄回调
    my_dock::wallpaper::BackdropPlayer::FrameTextureCallback frameTexture;  ///< 帧事件回调
    my_dock::wallpaper::PlaybackSpec lastSpec;                              ///< 最近一次下发的参数
};

/**
 * @brief 进程内的假播放器。
 */
class FakePlayer final : public my_dock::wallpaper::BackdropPlayer
{
public:
    /**
     * @brief 构造。
     * @param state 共享状态；生命周期长于播放器。
     */
    explicit FakePlayer(FakePlayerState* state) : m_state(state)
    {
    }

    /// @copydoc BackdropPlayer::start
    bool start(const my_dock::wallpaper::PlaybackSpec& spec, QString* error) override
    {
        Q_UNUSED(error)
        ++m_state->started;
        m_state->lastSpec = spec;
        return true;
    }

    /// @copydoc BackdropPlayer::setTextureHandlesCallback
    void setTextureHandlesCallback(TextureHandlesCallback callback) override
    {
        m_state->textureHandles = std::move(callback);
    }

    /// @copydoc BackdropPlayer::setFrameTextureCallback
    void setFrameTextureCallback(FrameTextureCallback callback) override
    {
        m_state->frameTexture = std::move(callback);
    }

    /// @copydoc BackdropPlayer::updateSpec
    void updateSpec(const my_dock::wallpaper::PlaybackSpec& spec) override
    {
        ++m_state->specUpdates;
        m_state->lastSpec = spec;
    }

    /// @copydoc BackdropPlayer::pause
    void pause() override
    {
        ++m_state->paused;
    }

    /// @copydoc BackdropPlayer::resume
    void resume() override
    {
        ++m_state->resumed;
    }

    /// @copydoc BackdropPlayer::isAnimated
    bool isAnimated() const override
    {
        return true;
    }

    /// @copydoc BackdropPlayer::hasFailed
    bool hasFailed(QString* error) const override
    {
        if (m_state->failed && error != nullptr)
        {
            *error = QStringLiteral("fake failure");
        }
        return m_state->failed;
    }

    /// @copydoc BackdropPlayer::takeFrame
    std::optional<QImage> takeFrame() override
    {
        if (m_state->frames.isEmpty())
        {
            return std::nullopt;
        }
        return m_state->frames.takeFirst();
    }

    /// @copydoc BackdropPlayer::setFrameReadyCallback
    void setFrameReadyCallback(FrameReadyCallback callback) override
    {
        m_state->frameReady = std::move(callback);
    }

private:
    FakePlayerState* m_state{nullptr};  ///< 共享状态（不持有）
};

/**
 * @brief 内存里的假背景环境：WE 当前壁纸是 video 项目，系统壁纸是一张真实 PNG。
 */
struct FakeBackdropEnvironment
{
    QHash<QString, QByteArray> contents;  ///< 可读文件
    QSet<QString> files;                  ///< 存在的文件
    QString systemWallpaper;              ///< 系统壁纸路径（真实文件）

    /**
     * @brief 准备 config.json 与 project.json。
     * @param systemWallpaperPath 系统壁纸路径。
     */
    explicit FakeBackdropEnvironment(const QString& systemWallpaperPath)
        : systemWallpaper(systemWallpaperPath)
    {
        const QString config =
            QStringLiteral(R"({"me": {"general": {"wallpaperconfig": {"selectedwallpapers": )"
                           R"({"Monitor0": {"file": "%1"}}}}}})")
                .arg(kVideoPath);
        add(kInstallDir + QStringLiteral("/config.json"), config.toUtf8());
        add(kProjectDir + QStringLiteral("/project.json"),
            QByteArrayLiteral(R"({"type":"video","file":"clip.mp4"})"));
        add(kVideoPath, QByteArray());
        files.insert(systemWallpaper);
    }

    /**
     * @brief 加一个可读文件。
     * @param path 路径。
     * @param bytes 内容。
     */
    void add(const QString& path, const QByteArray& bytes)
    {
        contents.insert(path, bytes);
        files.insert(path);
    }

    /**
     * @brief 生成绑定到本环境的探测函数（按指针捕获，环境必须比窗口活得久）。
     * @return 探测函数集。
     */
    my_dock::wallpaper::BackdropProbes probes() const
    {
        my_dock::wallpaper::BackdropProbes result;
        result.wallpaperEngineInstallDir = []()
        {
            return kInstallDir;
        };
        result.wallpaperEngineRunning = []()
        {
            return true;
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
        result.currentUserName = []()
        {
            return QStringLiteral("me");
        };
        return result;
    }
};

/**
 * @brief 造 count 条测试条目。
 * @param count 条目数。
 * @return 条目列表。
 */
QList<my_dock::launcher::LaunchEntry> makeEntries(qsizetype count)
{
    QList<my_dock::launcher::LaunchEntry> entries;
    for (qsizetype index = 0; index < count; ++index)
    {
        my_dock::launcher::LaunchEntry entry;
        entry.id = QStringLiteral("id-%1").arg(static_cast<qlonglong>(index));
        entry.name = QStringLiteral("App %1").arg(static_cast<qlonglong>(index));
        entry.target =
            QStringLiteral("C:/my_dock_test/missing-%1.exe").arg(static_cast<qlonglong>(index));
        entry.source = my_dock::launcher::EntrySource::Programs;
        entries.append(entry);
    }
    return entries;
}

/**
 * @brief 造一帧纯色图。
 * @param color 颜色。
 * @return 64×48 的预乘 ARGB 图。
 */
QImage solidFrame(const QColor& color)
{
    QImage image(64, 48, QImage::Format_ARGB32_Premultiplied);
    image.fill(color);
    return image;
}

/**
 * @brief 模拟宿主发布一帧：放进待取队列并触发「帧就绪」回调。
 * @param state 假播放器状态。
 * @param image 帧。
 * @note 正常路径是「宿主 publish → 事件 → dock 回调取帧」，用例走同一个回调，
 *       不依赖兜底轮询，也就不会因为兜底间隔而变慢。
 */
void publishFrame(FakePlayerState& state, const QImage& image)
{
    state.frames.append(image);
    if (state.frameReady)
    {
        state.frameReady();
    }
}

/**
 * @brief 假帧层：记录「窗口内 GPU 背景层」收到的共享纹理事件。
 */
struct FakeFrameLayerState
{
    qint32 handleCalls{0};           ///< setSharedTextures 次数
    qint32 frameCalls{0};            ///< presentFrame 次数
    qint32 clearCalls{0};            ///< clearSharedTextures 次数
    QSize size;                      ///< 最近一次纹理尺寸
    QStringList handles;             ///< 最近一次句柄
    qint32 generation{-1};           ///< 最近一次环代号
    qint32 lastIndex{-1};            ///< 最近一次环下标
    qint32 lastFrameGeneration{-1};  ///< 最近一次帧事件的环代号
};

/**
 * @brief 进程内的假帧层。
 */
class FakeFrameLayer final : public my_dock::ui::BackdropFrameLayer
{
public:
    /**
     * @brief 构造。
     * @param state 共享状态；生命周期长于本对象。
     */
    explicit FakeFrameLayer(FakeFrameLayerState* state) : m_state(state)
    {
    }

    /// @copydoc BackdropFrameLayer::setSharedTextures
    bool setSharedTextures(const QSize& pixelSize, const QStringList& handles,
                           qint32 generation) override
    {
        ++m_state->handleCalls;
        m_state->size = pixelSize;
        m_state->handles = handles;
        m_state->generation = generation;
        return true;
    }

    /// @copydoc BackdropFrameLayer::presentFrame
    void presentFrame(qint32 index, qint32 generation) override
    {
        ++m_state->frameCalls;
        m_state->lastIndex = index;
        m_state->lastFrameGeneration = generation;
    }

    /// @copydoc BackdropFrameLayer::clearSharedTextures
    void clearSharedTextures() override
    {
        ++m_state->clearCalls;
    }

    /// @copydoc BackdropFrameLayer::hasVideoTexture
    bool hasVideoTexture() const override
    {
        return m_state->handleCalls > 0 && m_state->clearCalls == 0;
    }

private:
    FakeFrameLayerState* m_state{nullptr};  ///< 共享状态（不持有）
};
}  // namespace

/**
 * @brief 启动台动态背景用例。
 */
class LaunchPadDynamicBackdropTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void videoSource_usesFactoryAndShowsGradientUntilFirstFrame();
    /**
     * @brief 壁纸声音设置要随 spec 下发，改设置后只updateSpec不重建播放器。
     */
    void audioSettings_flowIntoSpec();
    void firstFrame_isPaintedWithOpacity();
    void playerFailure_fallsBackToSystemWallpaper();
    void factoryRefuses_fallsBackToSystemWallpaper();
    void hideAndShow_pauseAndResumePlayer();
    void slideIn_acceptsOnlyFirstFrame();
    void renderFps_capsBackdropFps();
    /**
     * @brief 共享纹理事件要转给窗口内 GPU 背景层，停止播放时要通知它丢纹理。
     */
    void frameLayer_receivesHandlesAndFrames();

private:
    /**
     * @brief 建窗口并接上假环境与假播放器。
     * @param window 目标窗口。
     * @param env 假环境。
     * @param state 假播放器状态。
     */
    static void prepare(my_dock::ui::LaunchPadWindow& window, const FakeBackdropEnvironment& env,
                        FakePlayerState& state);

    QTemporaryDir m_dir;        ///< 临时目录（系统壁纸 PNG）
    QString m_systemWallpaper;  ///< 系统壁纸路径
};

void LaunchPadDynamicBackdropTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    m_systemWallpaper = m_dir.filePath(QStringLiteral("system.png"));
    QImage image(48, 48, QImage::Format_ARGB32);
    image.fill(QColor(30, 60, 90));
    QVERIFY(image.save(m_systemWallpaper));
}

void LaunchPadDynamicBackdropTest::prepare(my_dock::ui::LaunchPadWindow& window,
                                           const FakeBackdropEnvironment& env,
                                           FakePlayerState& state)
{
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    my_dock::launcher::LaunchPadSettings settings;
    settings.backgroundSource = my_dock::launcher::LaunchPadBackgroundSource::WallpaperEngine;
    settings.backgroundPath = QString();
    settings.backgroundBlur = 0;
    settings.backgroundOpacity = my_dock::launcher::kDefaultBackgroundOpacity;
    LaunchPadWindowTestApi::setSettings(window, settings);
    LaunchPadWindowTestApi::setBackdropProbes(window, env.probes());
    window.setBackdropPlayerFactory(
        [&state](const my_dock::wallpaper::WallpaperDescriptor& descriptor)
            -> my_dock::wallpaper::BackdropPlayerPtr
        {
            ++state.created;
            if (state.refuseCreate ||
                !std::holds_alternative<my_dock::wallpaper::VideoSource>(descriptor.source))
            {
                return nullptr;
            }
            return std::make_unique<FakePlayer>(&state);
        });
    window.resize(640, 480);
}

void LaunchPadDynamicBackdropTest::videoSource_usesFactoryAndShowsGradientUntilFirstFrame()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(state.started >= 1, kWaitMs);

    QCOMPARE(state.created, 1);
    QVERIFY(LaunchPadWindowTestApi::hasBackdropPlayer(window));
    QVERIFY(LaunchPadWindowTestApi::framePollActive(window));
    QVERIFY(state.lastSpec.logicalSize == window.size());
    // 首帧到达前：不留静态位图，绘制走深色渐变
    QVERIFY(LaunchPadWindowTestApi::backgroundKey(window).isEmpty());
    QVERIFY(LaunchPadWindowTestApi::backdropFrame(window).isNull());
    QVERIFY(!window.grab().isNull());
    QCOMPARE(LaunchPadWindowTestApi::lastPaintedBackgroundOpacity(window), -1);

    // 同一来源再刷新一次只下发参数，不重建播放器
    LaunchPadWindowTestApi::reloadBackground(window);
    QCOMPARE(state.created, 1);
    QVERIFY(state.specUpdates >= 1);
}

void LaunchPadDynamicBackdropTest::audioSettings_flowIntoSpec()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);

    // 打开壁纸声音、音量 40：spec 里必须带上去，宿主才会出声
    my_dock::launcher::LaunchPadSettings settings = my_dock::launcher::LaunchPadSettings();
    settings.backgroundSource = my_dock::launcher::LaunchPadBackgroundSource::WallpaperEngine;
    settings.backgroundOpacity = my_dock::launcher::kDefaultBackgroundOpacity;
    settings.backgroundAudioEnabled = true;
    settings.backgroundAudioVolume = 40;
    LaunchPadWindowTestApi::setSettings(window, settings);

    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(state.started >= 1, kWaitMs);
    QVERIFY(state.lastSpec.audioEnabled);
    QCOMPARE(state.lastSpec.audioVolume, 40);

    // 改音量：只 updateSpec，不重建播放器
    const qint32 createdBefore = state.created;
    settings.backgroundAudioVolume = 85;
    LaunchPadWindowTestApi::setSettings(window, settings);
    LaunchPadWindowTestApi::reloadBackground(window);
    QCOMPARE(state.created, createdBefore);
    QCOMPARE(state.lastSpec.audioVolume, 85);

    // 关掉声音：同样只下发参数
    settings.backgroundAudioEnabled = false;
    LaunchPadWindowTestApi::setSettings(window, settings);
    LaunchPadWindowTestApi::reloadBackground(window);
    QVERIFY(!state.lastSpec.audioEnabled);
}

void LaunchPadDynamicBackdropTest::firstFrame_isPaintedWithOpacity()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(state.started >= 1, kWaitMs);

    publishFrame(state, solidFrame(QColor(200, 10, 10)));
    // 帧就绪回调是队列化的（不在播放器的回调栈里取帧），因此要等事件循环跑过一轮
    QTRY_VERIFY_WITH_TIMEOUT(!LaunchPadWindowTestApi::backdropFrame(window).isNull(), kWaitMs);
    const QImage frame = LaunchPadWindowTestApi::backdropFrame(window);
    QCOMPARE(frame.size(), QSize(64, 48));

    // 降采样帧按窗口逻辑尺寸铺满，叠加设置里的不透明度
    const QImage painted = window.grab().toImage();
    QVERIFY(!painted.isNull());
    QCOMPARE(LaunchPadWindowTestApi::lastPaintedBackgroundOpacity(window),
             my_dock::launcher::kDefaultBackgroundOpacity);
    const QPoint corner(painted.width() - 3, painted.height() - 3);
    QVERIFY2(qRed(painted.pixel(corner)) > qBlue(painted.pixel(corner)),
             "the upscaled frame must cover the bottom-right corner");
}

void LaunchPadDynamicBackdropTest::playerFailure_fallsBackToSystemWallpaper()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(state.started >= 1, kWaitMs);
    publishFrame(state, solidFrame(QColor(200, 10, 10)));
    QTRY_VERIFY_WITH_TIMEOUT(!LaunchPadWindowTestApi::backdropFrame(window).isNull(), kWaitMs);

    state.failed = true;
    LaunchPadWindowTestApi::pollBackdropFrame(window);
    QVERIFY(!LaunchPadWindowTestApi::hasBackdropPlayer(window));
    QVERIFY(LaunchPadWindowTestApi::backdropFrame(window).isNull());
    QVERIFY(!LaunchPadWindowTestApi::framePollActive(window));
    QVERIFY2(LaunchPadWindowTestApi::backgroundKey(window).startsWith(m_systemWallpaper),
             qPrintable(LaunchPadWindowTestApi::backgroundKey(window)));

    // 同一来源失败过：再刷新也不重建播放器，继续用系统壁纸
    LaunchPadWindowTestApi::reloadBackground(window);
    QCOMPARE(state.created, 1);
    QVERIFY(!LaunchPadWindowTestApi::hasBackdropPlayer(window));
    QVERIFY(!LaunchPadWindowTestApi::backgroundKey(window).isEmpty());
}

void LaunchPadDynamicBackdropTest::factoryRefuses_fallsBackToSystemWallpaper()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    state.refuseCreate = true;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(!LaunchPadWindowTestApi::backgroundKey(window).isEmpty(), kWaitMs);
    QCOMPARE(state.created, 1);
    QVERIFY(!LaunchPadWindowTestApi::hasBackdropPlayer(window));
    QVERIFY(LaunchPadWindowTestApi::backgroundKey(window).startsWith(m_systemWallpaper));
}

void LaunchPadDynamicBackdropTest::hideAndShow_pauseAndResumePlayer()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(state.started >= 1, kWaitMs);

    window.hide();
    QCOMPARE(state.paused, 1);
    QVERIFY(!LaunchPadWindowTestApi::framePollActive(window));

    window.show();
    QCOMPARE(state.resumed, 1);
    QVERIFY(LaunchPadWindowTestApi::framePollActive(window));
    QCOMPARE(state.created, 1);
}

void LaunchPadDynamicBackdropTest::slideIn_acceptsOnlyFirstFrame()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);
    LaunchPadWindowTestApi::setSlideAnimationEnabled(window, true);
    window.show();
    // 入场动画在第一次绘制后才起表：此刻仍处于入场阶段
    QVERIFY(LaunchPadWindowTestApi::slideAnimationActive(window));
    LaunchPadWindowTestApi::reloadBackground(window);
    QVERIFY(LaunchPadWindowTestApi::hasBackdropPlayer(window));

    publishFrame(state, solidFrame(QColor(200, 10, 10)));
    // 帧就绪回调是队列化的：等第一帧真正落到窗口上
    QTRY_COMPARE_WITH_TIMEOUT(LaunchPadWindowTestApi::backdropFrame(window).pixelColor(0, 0),
                              QColor(200, 10, 10), kWaitMs);
    // 入场期间再来一帧：只接收首帧，第二帧留在播放器里等入场结束
    publishFrame(state, solidFrame(QColor(10, 200, 10)));
    QCoreApplication::processEvents();
    QCOMPARE(LaunchPadWindowTestApi::backdropFrame(window).pixelColor(0, 0), QColor(200, 10, 10));
    QCOMPARE(state.frames.size(), 1);

    // 入场结束后恢复连续更新
    QTRY_VERIFY_WITH_TIMEOUT(!LaunchPadWindowTestApi::slideAnimationActive(window), kWaitMs);
    QTRY_COMPARE_WITH_TIMEOUT(LaunchPadWindowTestApi::backdropFrame(window).pixelColor(0, 0),
                              QColor(10, 200, 10), kWaitMs);
}

void LaunchPadDynamicBackdropTest::renderFps_capsBackdropFps()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);
    window.setRenderFps(120);
    QCOMPARE(LaunchPadWindowTestApi::backdropMaxFps(window),
             my_dock::wallpaper::kDefaultBackdropMaxFps);
    window.setRenderFps(30);
    QCOMPARE(LaunchPadWindowTestApi::backdropMaxFps(window), 30);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(state.started >= 1, kWaitMs);
    QCOMPARE(state.lastSpec.maxFps, 30);
}

void LaunchPadDynamicBackdropTest::frameLayer_receivesHandlesAndFrames()
{
    FakeBackdropEnvironment env(m_systemWallpaper);
    FakePlayerState state;
    my_dock::ui::LaunchPadWindow window;
    prepare(window, env, state);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(state.started >= 1, kWaitMs);
    // 播放器启动后回调已挂上；这时再接帧层，模拟窗口呈现方式下把控件注册进取景器
    QVERIFY(state.textureHandles != nullptr);
    QVERIFY(state.frameTexture != nullptr);
    FakeFrameLayerState layerState;
    FakeFrameLayer layer(&layerState);
    LaunchPadWindowTestApi::setFrameLayer(window, &layer);

    // 宿主重建纹理环：尺寸、句柄与环代号原样转给帧层
    state.textureHandles(QSize(3840, 2160), QStringList{QStringLiteral("11"), QStringLiteral("12")},
                         7);
    QCOMPARE(layerState.handleCalls, 1);
    QCOMPARE(layerState.size, QSize(3840, 2160));
    QCOMPARE(layerState.handles.size(), 2);
    QCOMPARE(layerState.generation, 7);

    // 帧事件带同一个环代号：转发；代号过期：丢弃
    state.frameTexture(1, 7);
    QCOMPARE(layerState.frameCalls, 1);
    QCOMPARE(layerState.lastIndex, 1);
    state.frameTexture(0, 6);
    QCOMPARE(layerState.frameCalls, 1);

    // 切回静态壁纸会停掉播放器，帧层必须被通知丢弃共享纹理
    my_dock::launcher::LaunchPadSettings staticSettings;
    staticSettings.backgroundSource = my_dock::launcher::LaunchPadBackgroundSource::CustomImage;
    staticSettings.backgroundPath = m_systemWallpaper;
    staticSettings.backgroundBlur = 0;
    LaunchPadWindowTestApi::setSettings(window, staticSettings);
    LaunchPadWindowTestApi::reloadBackground(window);
    QTRY_VERIFY_WITH_TIMEOUT(!LaunchPadWindowTestApi::hasBackdropPlayer(window), kWaitMs);
    QVERIFY(layerState.clearCalls >= 1);

    // 卸掉帧层：后续事件不再转给它
    LaunchPadWindowTestApi::setFrameLayer(window, nullptr);
}

QTEST_MAIN(LaunchPadDynamicBackdropTest)
#include "tst_launchpaddynamicbackdrop.moc"
