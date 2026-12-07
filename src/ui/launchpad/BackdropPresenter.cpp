/**
 * @file   BackdropPresenter.cpp
 * @brief  背景取景实现：来源解析、静态位图生成、动态播放器生命周期与帧轮询。
 */
#include <QDir>
#include <QFile>
#include <QLoggingCategory>
#include <QScreen>
#include <QWidget>
#include <optional>
#include <utility>
#include <variant>

#include "ui/launchpad/BackdropPresenter.hpp"
#include "wallpaper/BackdropFrameRate.hpp"
#include "win/system/DesktopWallpaper.hpp"
#include "win/system/WallpaperEngineProbe.hpp"

namespace my_dock::ui
{
namespace
{
Q_LOGGING_CATEGORY(lcBackdrop, "mydock.launchpad.backdrop")

/// 兜底轮询间隔（毫秒）：正常取帧由播放器的「帧就绪」回调驱动，这个间隔只在事件丢失时补取。
constexpr qint32 kFrameFallbackPollMs = 250;

/// @brief 由壁纸描述生成「来源 + 显示器」的身份键。
QString backdropSourceKey(const wallpaper::WallpaperDescriptor& descriptor)
{
    QString key = std::visit(
        [](const auto& source) -> QString
        {
            using Source = std::decay_t<decltype(source)>;
            if constexpr (std::is_same_v<Source, wallpaper::ImageSource>)
            {
                return QStringLiteral("image|") + source.path;
            }
            else if constexpr (std::is_same_v<Source, wallpaper::VideoSource>)
            {
                return QStringLiteral("video|") + source.path;
            }
            else
            {
                return QStringLiteral("scene|") + source.projectDir + QLatin1Char('|') +
                       source.pkgPath;
            }
        },
        descriptor.source);
    key += QLatin1Char('|');
    key += descriptor.monitorKey;
    return key;
}

/// @brief 取静态图片来源的路径；不是图片来源时为空。
QString staticImagePath(const wallpaper::WallpaperDescriptor& descriptor)
{
    if (const auto* image = std::get_if<wallpaper::ImageSource>(&descriptor.source))
    {
        return image->path;
    }
    return {};
}

/// @brief 把界面层的背景来源映射成解析器偏好。
wallpaper::BackdropPreference backdropPreference(launcher::LaunchPadBackgroundSource source)
{
    switch (source)
    {
        case launcher::LaunchPadBackgroundSource::WallpaperEngine:
            return wallpaper::BackdropPreference::WallpaperEngine;
        case launcher::LaunchPadBackgroundSource::CustomImage:
            return wallpaper::BackdropPreference::CustomImage;
        case launcher::LaunchPadBackgroundSource::SolidColor:
        case launcher::LaunchPadBackgroundSource::SystemWallpaper:
        default:
            return wallpaper::BackdropPreference::SystemWallpaper;
    }
}
}  // namespace

BackdropPresenter::BackdropPresenter(QObject* parent) : QObject(parent)
{
    // 动态背景的帧由播放器的「帧就绪」回调送达；这个定时器只是兜底：
    // 事件丢失或宿主重启期间没有通知时，最迟 250ms 补取一次。
    // 兜底间隔是几百毫秒，用粗粒度定时器即可：精确定时器会抬高系统定时器精度、
    // 破坏定时器合并，白白增加唤醒与功耗
    m_framePollTimer.setTimerType(Qt::CoarseTimer);
    m_framePollTimer.setInterval(kFrameFallbackPollMs);
    connect(&m_framePollTimer, &QTimer::timeout, this, &BackdropPresenter::pollFrame);
    // 合成节拍：每次桌面合成完成时按「每 N 个刷新周期一帧」重绘；拿不到合成节拍就退回
    // 「收到新帧就重绘」
    connect(&m_compositionTicker, &CompositionTicker::tick, this,
            &BackdropPresenter::onCompositionTick);
    connect(&m_compositionTicker, &CompositionTicker::failed, this,
            &BackdropPresenter::onCompositionUnavailable);
    m_probes = win::makeBackdropProbes();
#if defined(MYDOCK_TESTING)
    // 测试目标默认不读本机 Wallpaper Engine：来源判定退化为「自定义背景 → 系统壁纸」，
    // 与接入动态背景之前的行为一致；需要 WE 来源的用例经 TestApi 注入探测函数
    m_probes.wallpaperEngineInstallDir = []()
    {
        return QString();
    };
#endif  // MYDOCK_TESTING
}

BackdropPresenter::~BackdropPresenter() = default;

void BackdropPresenter::setCallbacks(Callbacks callbacks)
{
    m_callbacks = std::move(callbacks);
}

void BackdropPresenter::setPreferWindowPresentation(bool prefer)
{
    m_preferWindowPresentation = prefer;
}

void BackdropPresenter::setFrameLayer(BackdropFrameLayer* layer)
{
    m_frameLayer = layer;
}

bool BackdropPresenter::windowLayerHasVideo() const
{
    return m_frameLayer != nullptr && m_frameLayer->hasVideoTexture();
}

bool BackdropPresenter::attachCompositor(void* visual, void* d3dDevice, void* compositionDevice)
{
    return m_compositor.attachToVisual(visual, d3dDevice, compositionDevice);
}

bool BackdropPresenter::isCompositorReady() const
{
    return m_compositor.isReady();
}

void BackdropPresenter::setBackdropOpacity(qreal opacity)
{
    m_compositorOpacity = opacity;
    m_compositor.setOpacity(opacity);
}

void BackdropPresenter::setPlayerFactory(PlayerFactory factory)
{
    m_playerFactory = std::move(factory);
    // 换了创建函数：之前失败过的来源允许重新尝试
    m_failedDynamicKey.clear();
}

void BackdropPresenter::setMaxFps(qint32 maxFps)
{
    const qint32 clamped = qMax<qint32>(1, maxFps);
    if (m_maxFps == clamped)
    {
        return;
    }
    m_maxFps = clamped;
    // 帧率变了，dock 侧的呈现节拍（每 N 个刷新周期换一帧）也要跟着重算，
    // 否则宿主按新帧率发布、dock 还按旧周期重绘
    syncVsyncPacing();
    // 帧率随 spec 下发给宿主。这里必须有设置回调才算得出完整 spec，
    // 否则会用默认值把宿主当前的参数覆盖掉；没有回调时只记录、不下发
    if (m_player != nullptr && m_callbacks.settings != nullptr)
    {
        const launcher::LaunchPadSettings settings = currentSettings();
        m_player->updateSpec(playbackSpec(settings.backgroundBlur));
    }
}

bool BackdropPresenter::framePollActive() const
{
    return m_framePollTimer.isActive();
}

qint32 BackdropPresenter::maxFps() const
{
    return m_maxFps;
}

void BackdropPresenter::reload()
{
    const launcher::LaunchPadSettings current = currentSettings();
    const qint32 blur = qBound<qint32>(launcher::kMinBackgroundBlur, current.backgroundBlur,
                                       launcher::kMaxBackgroundBlur);

    if (current.backgroundSource == launcher::LaunchPadBackgroundSource::SolidColor)
    {
        // 纯色不读盘、不解码：停掉动态播放器并清掉静态位图，避免旧背景叠在纯色上
        stopDynamicBackdrop();
        m_failedDynamicKey.clear();
        refreshStaticBackdrop(QString(), blur);
        m_solidBackdrop = QColor(current.backgroundColor);
        if (!m_solidBackdrop.isValid())
        {
            m_solidBackdrop = QColor(launcher::defaultBackgroundColor());
        }
        if (m_callbacks.applyWindowBlur != nullptr)
        {
            m_callbacks.applyWindowBlur();
        }
        if (m_callbacks.repaint != nullptr)
        {
            m_callbacks.repaint();
        }
        return;
    }

    m_solidBackdrop = QColor();
    wallpaper::BackdropRequest request;
    request.preference = backdropPreference(current.backgroundSource);
    request.customPath = current.backgroundPath;
    request.monitorIndex = m_callbacks.monitorIndex != nullptr ? m_callbacks.monitorIndex() : 0;
    QString diagnostics;
    const std::optional<wallpaper::WallpaperDescriptor> descriptor =
        wallpaper::resolveBackdrop(request, m_probes, &diagnostics);
    qCDebug(lcBackdrop).noquote() << "backdrop resolve:" << diagnostics;

    if (!descriptor.has_value())
    {
        stopDynamicBackdrop();
        refreshStaticBackdrop(QString(), blur);
        return;
    }
    if (wallpaper::isStaticImageSource(descriptor->source))
    {
        stopDynamicBackdrop();
        refreshStaticBackdrop(staticImagePath(*descriptor), blur);
        return;
    }

    const QString key = backdropSourceKey(*descriptor);
    if (key != m_failedDynamicKey && startDynamicBackdrop(*descriptor, key, blur))
    {
        // 动态背景工作中：不保留静态位图，首帧到达前按「没有背景」画深色渐变
        refreshStaticBackdrop(QString(), blur);
        return;
    }
    // 动态来源不可用（没有创建函数、启动失败或之前播放失败过）：回退到系统壁纸
    m_failedDynamicKey = key;
    stopDynamicBackdrop();
    refreshStaticBackdrop(m_probes.systemWallpaperPath ? m_probes.systemWallpaperPath() : QString(),
                          blur);
}

void BackdropPresenter::refreshStaticBackdrop(const QString& path, qint32 blur)
{
    LaunchPadBackdropRequest request;
    request.path = path;
    request.logicalSize = m_callbacks.logicalSize != nullptr ? m_callbacks.logicalSize() : QSize();
    request.devicePixelRatio =
        m_callbacks.devicePixelRatio != nullptr ? m_callbacks.devicePixelRatio() : 1.0;
    request.blur = blur;
    if (m_backdrop.refresh(request))
    {
        ++m_reloadCount;
    }
}

bool BackdropPresenter::startDynamicBackdrop(const wallpaper::WallpaperDescriptor& descriptor,
                                             const QString& key, qint32 blur)
{
    const wallpaper::PlaybackSpec spec = playbackSpec(blur);
    if (m_player != nullptr && m_playerKey == key)
    {
        // 同一来源：只下发新的尺寸 / 模糊 / 帧率，播放器自己判断要不要重建共享内存
        m_player->updateSpec(spec);
        return !m_player->hasFailed(nullptr);
    }
    stopDynamicBackdrop();
    if (!m_playerFactory)
    {
        return false;
    }
    m_player = m_playerFactory(descriptor);
    if (m_player == nullptr)
    {
        return false;
    }
    QString error;
    if (!m_player->start(spec, &error))
    {
        qCWarning(lcBackdrop).noquote() << "dynamic backdrop start failed:" << error;
        m_player.reset();
        return false;
    }
    m_playerKey = key;
    // 帧就绪由播放器回调驱动：宿主每发布一帧就叫醒 dock 取帧，dock 不再按固定周期采样
    attachFrameReadyCallback();
    // 播放器晚于窗口创建时，合成节拍要在这里补上（窗口 show 时它还是空的）
    syncVsyncPacing();
    // 刚 start() 的播放器已经在出帧：这里只决定要不要开始兜底轮询，
    // 不再调 resume()，否则「隐藏 → 显示」时会把同一次恢复算两遍。
    // vsync 节拍在跑时绝不能起兜底轮询：它会在任意相位补一次重绘，把帧时长打乱
    if (m_refreshPeriods <= 0 && (m_callbacks.isVisible == nullptr || m_callbacks.isVisible()))
    {
        m_framePollTimer.start();
    }
    qCInfo(lcBackdrop).noquote() << "dynamic backdrop started:" << key;
    return true;
}

void BackdropPresenter::stopDynamicBackdrop()
{
    m_framePollTimer.stop();
    m_compositionTicker.stop();
    m_frameTakePending = false;
    m_player.reset();
    m_playerKey.clear();
    m_backdropFrame = QImage();
    // 播放器没了，共享纹理环随之失效：窗口内的 GPU 背景层不能继续采样
    if (m_frameLayer != nullptr)
    {
        m_frameLayer->clearSharedTextures();
        m_windowLayerHadVideo = false;
        // GPU 层不再有画面，绘制层要重新铺满整窗（静态壁纸 / 兜底渐变）
        if (m_callbacks.repaint)
        {
            m_callbacks.repaint();
        }
    }
}

void BackdropPresenter::attachFrameReadyCallback()
{
    if (m_player == nullptr)
    {
        return;
    }
    // 诊断：把合成器链路上的关键结果写到 %TEMP%\my_dock-perf\dock-dcomp.log（MYDOCK_DOCK_LOG=1）
    static const bool dcompLog = qEnvironmentVariableIntValue("MYDOCK_DOCK_LOG") == 1;
    const auto logLine = [](const QString& text)
    {
        const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("my_dock-perf"));
        QDir().mkpath(dir);
        QFile file(QDir(dir).filePath(QStringLiteral("dock-dcomp.log")));
        if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        {
            file.write(text.toUtf8());
            file.write("\n");
            file.flush();
        }
    };
    // 窗口呈现方式：句柄到了就打开共享纹理，每帧把下标交给呈现层
    m_player->setTextureHandlesCallback(
        [this, &logLine](QSize frameSize, const QStringList& handles, qint32 generation)
        {
            m_compositorGeneration = generation;
            if (dcompLog)
            {
                logLine(QStringLiteral("textureHandles size=%1x%2 count=%3 generation=%4")
                            .arg(frameSize.width())
                            .arg(frameSize.height())
                            .arg(handles.size())
                            .arg(generation));
            }
            if (m_frameLayer != nullptr)
            {
                if (!m_frameLayer->setSharedTextures(frameSize, handles, generation))
                {
                    qCWarning(lcBackdrop) << "frame layer rejected shared textures";
                }
                // 纹理环建好前窗口画的是自己的背景（静态壁纸 / 兜底渐变），
                // 现在要改由 GPU 层显示：请求一次重绘让绘制层不再铺满整窗
                if (m_callbacks.repaint)
                {
                    m_callbacks.repaint();
                }
                return;
            }
            if (!m_compositor.setHandles(frameSize, handles))
            {
                qCWarning(lcBackdrop) << "shared texture handles rejected, staying on pixels";
                return;
            }
            m_compositor.setOpacity(m_compositorOpacity);
        });
    m_player->setFrameTextureCallback(
        [this, &logLine](qint32 index, qint32 generation)
        {
            if (dcompLog && index == 0)
            {
                logLine(QStringLiteral("frameTexture index=%1 generation=%2")
                            .arg(index)
                            .arg(generation));
            }
            if (generation != m_compositorGeneration)
            {
                // 环重建过：旧句柄已失效，等新的 textureHandles 事件
                return;
            }
            if (m_frameLayer != nullptr)
            {
                m_frameLayer->presentFrame(index, generation);
                // 第一帧真正到手上时纹理才建好：这时再请求一次重绘，绘制层才会让出背景。
                // 句柄事件那一刻纹理还只是「待建立」，绘制层仍会去铺自己的背景
                if (!m_windowLayerHadVideo && m_frameLayer->hasVideoTexture())
                {
                    m_windowLayerHadVideo = true;
                    if (m_callbacks.repaint)
                    {
                        m_callbacks.repaint();
                    }
                }
                return;
            }
            m_compositor.setFrame(index);
        });
    m_player->setFrameReadyCallback(
        [this]()
        {
            // 合成节拍在跑时，重绘只由 vsync 驱动：收到新帧只更新「最新帧」，不在任意相位重绘，
            // 否则一帧里画两次、下一帧一次都不画，屏上时长又乱了
            if (m_compositionTicker.isRunning())
            {
                return;
            }
            // 队列化取帧：不在播放器自己的回调栈里取帧 / 重绘 —— 取帧时若判定播放器失败会
            // 销毁播放器，而此刻正停在它的 std::function 里；队列化顺带把同一批到达的多条
            // 唤醒合并成一次
            if (m_frameTakePending)
            {
                return;
            }
            m_frameTakePending = true;
            const bool queued = QMetaObject::invokeMethod(
                this,
                [this]()
                {
                    m_frameTakePending = false;
                    pollFrame();
                },
                Qt::QueuedConnection);
            if (!queued)
            {
                // 投递失败（接收者没有事件分发器）：立刻复位，别把后续通知一起吞掉
                m_frameTakePending = false;
            }
        });
}

void BackdropPresenter::pollFrame()
{
    if (m_player == nullptr)
    {
        m_framePollTimer.stop();
        return;
    }
    QString error;
    if (m_player->hasFailed(&error))
    {
        // 播放中失败（辅助进程放弃、解码 / 渲染致命错误）：同一来源不再重试，回退到系统壁纸
        qCWarning(lcBackdrop).noquote() << "dynamic backdrop failed:" << error;
        m_failedDynamicKey = m_playerKey;
        stopDynamicBackdrop();
        const launcher::LaunchPadSettings settings = currentSettings();
        refreshStaticBackdrop(
            m_probes.systemWallpaperPath ? m_probes.systemWallpaperPath() : QString(),
            qBound<qint32>(launcher::kMinBackgroundBlur, settings.backgroundBlur,
                           launcher::kMaxBackgroundBlur));
        if (m_callbacks.applyWindowBlur != nullptr)
        {
            m_callbacks.applyWindowBlur();
        }
        if (m_callbacks.repaint != nullptr)
        {
            m_callbacks.repaint();
        }
        return;
    }
    // 入场动画期间只接收第一帧：整屏换帧会和逐列滑入争同一帧的绘制时间
    const bool opening = m_callbacks.openingAnimation != nullptr && m_callbacks.openingAnimation();
    if (opening && !m_backdropFrame.isNull())
    {
        return;
    }
    std::optional<QImage> frame = m_player->takeFrame();
    if (!frame.has_value())
    {
        return;
    }
    const bool first = m_backdropFrame.isNull();
    m_backdropFrame = std::move(*frame);
    if (first && m_callbacks.applyWindowBlur != nullptr)
    {
        // 有了可用帧：系统模糊兜底不再需要
        m_callbacks.applyWindowBlur();
    }
    if (m_callbacks.repaint != nullptr)
    {
        m_callbacks.repaint();
    }
}

wallpaper::PlaybackSpec BackdropPresenter::playbackSpec(qint32 blur) const
{
    const launcher::LaunchPadSettings settings = currentSettings();
    wallpaper::PlaybackSpec spec;
    spec.logicalSize = m_callbacks.logicalSize != nullptr ? m_callbacks.logicalSize() : QSize();
    spec.devicePixelRatio =
        m_callbacks.devicePixelRatio != nullptr ? m_callbacks.devicePixelRatio() : 1.0;
    spec.blur = blur;
    // 视频由启动台窗口内的 GPU 控件采样共享纹理显示：宿主改按共享纹理环交付，不再走共享内存像素
    spec.presentMode = m_preferWindowPresentation ? wallpaper::BackdropPresentMode::Window
                                                  : wallpaper::BackdropPresentMode::Pixels;
    // 帧率取「刷新率的整数分之一」：30fps 在 120Hz 上应当是每 4 个刷新周期一帧，
    // 否则屏幕上的帧时长会在 N / N+1 个周期之间来回跳（肉眼可见的微微一顿）
    const qreal refreshHz = m_callbacks.refreshHz != nullptr ? m_callbacks.refreshHz() : 0.0;
    // 用例跑在最小平台上，刷新率取决于测试机（144Hz 会算成 24、165Hz 会算成 15）：
    // 测试构建里固定用设置值，保证断言与机器无关
#if defined(MYDOCK_TESTING)
    spec.maxFps = m_maxFps;
#else
    spec.maxFps = wallpaper::chooseBackdropFps(m_maxFps, refreshHz);
#endif  // MYDOCK_TESTING
    spec.displayRefreshHz = refreshHz;
    // 壁纸音轨：静态来源（系统壁纸 / 纯色 / 指定图片）本来就没有音轨，宿主会忽略这两个字段
    spec.audioEnabled = settings.backgroundAudioEnabled;
    spec.audioVolume = settings.backgroundAudioVolume;
    return spec;
}

launcher::LaunchPadSettings BackdropPresenter::currentSettings() const
{
    if (m_callbacks.settings != nullptr)
    {
        return m_callbacks.settings();
    }
    return launcher::LaunchPadSettings();
}

/**
 * @brief 一次桌面合成完成：按「每 N 个刷新周期换一帧」重绘。
 *
 * 隐藏后可能还有一拍 tick 已经在队列里（停止节拍时正在投递），所以这里必须再看一次可见性，
 * 否则会在不可见窗口上取帧与重绘 —— 与 pausePlayback() 的约定相反。
 */
void BackdropPresenter::onCompositionTick()
{
    if (m_player == nullptr || m_refreshPeriods <= 0)
    {
        return;
    }
    if (m_callbacks.isVisible != nullptr && !m_callbacks.isVisible())
    {
        return;
    }
    // 节拍已经在工作线程里按真实合成次数节流（每 N 个合成一次），这里直接重绘：
    // 取最新一帧，内容没更新时画面保持不变，帧在屏时长仍恒定
    pollFrame();
}

/**
 * @brief 合成节拍不可用（DwmFlush 失败或合成未被驱动）时的回退。
 *
 * 关掉节拍、清掉周期数，并把「帧就绪 → 重绘」需要的兜底轮询恢复起来。
 */
void BackdropPresenter::onCompositionUnavailable()
{
    qCInfo(lcBackdrop) << "vsync pacing unavailable, falling back to frame-ready repaint";
    m_refreshPeriods = 0;
    m_compositionTicker.stop();
    // 回退路径靠 frameReady 重绘，兜底轮询必须一起回来（否则丢一次唤醒就冻住一帧）
    if (m_player != nullptr && (m_callbacks.isVisible == nullptr || m_callbacks.isVisible()))
    {
        m_framePollTimer.start();
    }
}

/**
 * @brief 按当前刷新率与帧率决定是否启用合成节拍。
 *
 * 播放器可能晚于窗口创建（窗口 show 时还没有播放器），所以启动播放与创建播放器两处都要调用，
 * 帧率设置变化时也用它重新对齐。节拍可用时停掉兜底轮询（它会在任意相位补画），
 * 不可用时反过来把兜底轮询恢复起来；窗口不可见时不起节拍。
 */
void BackdropPresenter::syncVsyncPacing()
{
#if defined(MYDOCK_TESTING)
    // 用例跑在无头 / 最小平台上，没有真实的桌面合成（DwmFlush 只在真实桌面生效）：
    // 始终走「事件驱动 + 兜底轮询」，保证 hide/show、入场动画等行为可断言
    constexpr bool kVsyncPacingAvailable = false;
#else
    constexpr bool kVsyncPacingAvailable = true;
#endif  // MYDOCK_TESTING

    // 按刷新率决定是否启用合成节拍；刷新率未知时不启节拍，重绘由 frameReady + 兜底轮询驱动
    const qreal refreshHz =
        kVsyncPacingAvailable && m_callbacks.refreshHz != nullptr ? m_callbacks.refreshHz() : 0.0;
    const qint32 effectiveFps = wallpaper::chooseBackdropFps(m_maxFps, refreshHz);
    m_refreshPeriods = wallpaper::refreshPeriodsFor(effectiveFps, refreshHz);
    qCInfo(lcBackdrop).noquote() << "[vsync] refreshHz=" << refreshHz << "maxFps=" << m_maxFps
                                 << "effectiveFps=" << effectiveFps
                                 << "periods=" << m_refreshPeriods;
    if (m_player == nullptr || m_refreshPeriods <= 0)
    {
        m_compositionTicker.stop();
        // 与 onCompositionUnavailable() 一致：退回「收到新帧就重绘」时兜底轮询必须一起回来，
        // 否则丢一次唤醒就冻住一帧
        if (m_player != nullptr && (m_callbacks.isVisible == nullptr || m_callbacks.isVisible()))
        {
            m_framePollTimer.start();
        }
        return;
    }
    // 隐藏时不起节拍：否则线程照常按周期投递 tick，onCompositionTick() 又一个个丢掉，
    // 白白唤醒 GUI 线程
    if (m_callbacks.isVisible != nullptr && !m_callbacks.isVisible())
    {
        m_compositionTicker.stop();
        return;
    }
    // 合成节拍在跑时不需要兜底轮询：它会以任意相位补一次重绘，把恒定的帧时长打乱
    m_framePollTimer.stop();
    // 每 N 个真实合成换一帧（N = 刷新率 / 帧率的整数比）
    m_compositionTicker.start(m_refreshPeriods);
}

/**
 * @brief 恢复播放：同步节拍、恢复播放器与帧就绪回调。
 *
 * 首次打开时播放器还在异步创建，此时只同步节拍与兜底轮询；播放器建好后由
 * startDynamicBackdrop() 再同步一次。
 */
void BackdropPresenter::startPlayback()
{
    syncVsyncPacing();
    if (m_player == nullptr)
    {
        // 首次打开时播放器是异步创建的：startDynamicBackdrop() 里会再同步一次
        return;
    }
    m_player->resume();
    attachFrameReadyCallback();
    // 兜底轮询只在没有合成节拍时使用（有 vsync 时重绘完全由合成边界驱动）
    if (m_refreshPeriods > 0)
    {
        m_framePollTimer.stop();
    }
    else
    {
        m_framePollTimer.start();
    }
}

void BackdropPresenter::pausePlayback()
{
    m_framePollTimer.stop();
    m_compositionTicker.stop();
    // 连「帧就绪」回调一起摘掉：隐藏期间宿主可能还有几分之一秒的在途事件，
    // 留着它会让 pollFrame 在不可见窗口上取帧 / 重绘
    m_frameTakePending = false;
    if (m_player != nullptr)
    {
        m_player->setFrameReadyCallback({});
        m_player->pause();
    }
}

void BackdropPresenter::stop()
{
    stopDynamicBackdrop();
}

QColor BackdropPresenter::solidColor() const
{
    return m_solidBackdrop;
}

QImage BackdropPresenter::frame() const
{
    return m_backdropFrame;
}

const LaunchPadBackdrop& BackdropPresenter::staticBackdrop() const
{
    return m_backdrop;
}

bool BackdropPresenter::hasPlayer() const
{
    return m_player != nullptr;
}

QString BackdropPresenter::playerKey() const
{
    return m_playerKey;
}

qint32 BackdropPresenter::reloadCount() const
{
    return m_reloadCount;
}

wallpaper::BackdropProbes& BackdropPresenter::probes()
{
    return m_probes;
}
}  // namespace my_dock::ui