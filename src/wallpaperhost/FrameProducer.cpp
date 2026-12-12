/**
 * @file   FrameProducer.cpp
 * @brief  出帧器的实现：来源打开、墙钟节拍的视频取帧、场景渲染与共享内存发布。
 *
 * @details
 * - 视频：`VideoPacing` 记录已解码帧的累计时长（跨循环累加）。每拍把解码推进到
 *   `playedMs()`，**只对跨过墙钟点的那一帧**做缩放与回读（每拍至多一次）；落后超过
 *   `kMaxVideoLagMs` 时把节奏位置对齐到墙钟、不再逐帧补时间。被跳过的帧只付解码的
 *   0.2 ms，因此即使回读变慢也不会出现「越追越慢」的自锁；
 * - 场景：每拍按 `playedMs()` 渲染一帧；静态场景只渲染第一帧；
 * - 共享内存写端在 `openSource()` / `applySpec()` 时按 `SurfaceInfo` 打开，尺寸与代号
 *   由写端逐项核对，任何一项不符都上报 `surface_invalid`。
 */
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QTimer>
#include <QtMath>
#include <type_traits>
#include <utility>
#include <variant>

#include "wallpaper/client/WallpaperIpc.hpp"
#include "wallpaper/common/geometry/BackdropGeometry.hpp"
#include "wallpaperhost/EmbeddedVideo.hpp"
#include "wallpaperhost/FrameProducer.hpp"

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

namespace my_dock::wallpaperhost
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcFrameProducer, "mydock.wallpaper.host")
}  // namespace

FrameProducer::FrameProducer(QString cacheDir, QObject* parent)
    : QObject(parent), m_cacheDir(std::move(cacheDir))
{
    // 节拍用单调时钟：系统时间被校正（向前或向后跳）时定时器不该跟着跳
    m_pacerClock.start();
    // 定时器以本对象为父：moveToThread 时一起进入工作线程。
    // 用单次触发而不是重复触发：每拍结束后按绝对截止时刻自己排下一拍，
    // 单拍内的耗时会被下一拍的等待吸收，发布间隔不会随负载漂移
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this,
            [this]()
            {
                produce(false);
                armNextTick();
            });
}

FrameProducer::~FrameProducer() = default;

void FrameProducer::openSource(const wallpaper::WallpaperDescriptor& descriptor,
                               const wallpaper::PlaybackSpec& spec,
                               const wallpaper::SurfaceInfo& surface)
{
    closeSource();
    m_spec = spec;
    m_frameSize = surface.frameSize;
    m_paused = false;

    QString error;
    if (!openWriter(surface, &error))
    {
        fail(wallpaper::WallpaperErrorCode::SurfaceInvalid, error);
        return;
    }

    wallpaper::WallpaperErrorCode code = wallpaper::WallpaperErrorCode::SourceUnavailable;
    const bool opened = std::visit(
        [&](const auto& source) -> bool
        {
            using Source = std::decay_t<decltype(source)>;
            if constexpr (std::is_same_v<Source, wallpaper::VideoSource>)
            {
                code = wallpaper::WallpaperErrorCode::DecodeFailed;
                if (!QFileInfo(source.path).isFile())
                {
                    code = wallpaper::WallpaperErrorCode::SourceUnavailable;
                    error = QStringLiteral("视频文件不存在");
                    return false;
                }
                return openVideo(source.path, &error);
            }
            else if constexpr (std::is_same_v<Source, wallpaper::SceneSource>)
            {
                return openScene(source, &code, &error);
            }
            else
            {
                // 静态图片留在 dock 进程里解码，不该发到辅助进程
                code = wallpaper::WallpaperErrorCode::Unsupported;
                error = QStringLiteral("辅助进程不处理静态图片来源");
                return false;
            }
        },
        descriptor.source);
    if (!opened)
    {
        fail(code, error);
        return;
    }

    m_playedBeforeMs = 0;
    m_pacing.reset();
    m_clock.start();
    if (produce(true))
    {
        // 硬解回读是非阻塞的：第一次 convert 只是把这一帧交给 GPU，图像下一拍才出，
        // 这里再补一次把这帧取出来（否则「打开后暂停」会一直没有画面）
        produce(true);
        updateTimer();
    }
}

bool FrameProducer::openVideo(const QString& path, QString* error)
{
    // 硬解优先（Options 默认 preferHardware）：硬解帧在 GPU 上缩放到目标尺寸后只回读小帧，
    // 4K 源比软解快一倍以上；设备或视频处理器不可用时解码器自行回退到自适应线程的软解
    if (m_spec.presentMode == wallpaper::BackdropPresentMode::Window)
    {
        // 解码器还没创建时就把共享纹理环建好（自有设备，不碰解码器设备）
        const bool ringReady = m_ring.create(m_frameSize, 3);
        m_ringProxiesReady = false;  // 新建/重建都让旧代理失效
        qCInfo(lcFrameProducer) << "ring created before decode:" << ringReady << "generation"
                                << m_ring.generation();
    }
    wallpaper::media::VideoDecoder::Options options;
    options.targetSize = m_frameSize;
    options.loop = true;
    if (!m_decoder.open(path, options, error))
    {
        return false;
    }
    m_mode = Mode::Video;
    m_animated = true;
    m_backend = wallpaper::videoBackendKey();
    m_videoPath = path;
    m_audioUnavailable = false;  // 换了文件：重新给音轨一次机会
    qCInfo(lcFrameProducer) << "video opened, source" << m_decoder.sourceSize() << "frame"
                            << m_frameSize;
    // 环已在 openVideo 开头建好（那时还没有解码器）；这里在解码器设备上打开代理纹理
    if (m_spec.presentMode == wallpaper::BackdropPresentMode::Window)
    {
        if (ID3D11Device* sharedDevice = m_decoder.hardwareDevice(); sharedDevice != nullptr)
        {
            const bool proxiesReady = m_ring.attachProxies(sharedDevice);
            m_ringProxiesReady = proxiesReady;
            qCInfo(lcFrameProducer) << "ring proxies at open:" << proxiesReady << "device"
                                    << reinterpret_cast<quintptr>(sharedDevice);
            if (proxiesReady)
            {
                // 句柄在此刻才可用：通知 dock 取句柄（环在解码器创建前就建好了）
                emit textureRingReady(m_ring.frameSize(), m_ring.generation());
            }
        }
    }
    syncAudio();
    return true;
}

void FrameProducer::syncAudio()
{
    // 音轨只在视频来源下有意义：场景的内嵌视频走的就是 openVideo，纯场景没有音轨
    if (m_mode != Mode::Video || m_videoPath.isEmpty() || !m_spec.audioEnabled)
    {
        m_audio.stop();
        m_audioUnavailable = false;  // 关掉声音后重新打开会再试一次
        return;
    }
    if (m_audio.isActive())
    {
        m_audio.setVolume(m_spec.audioVolume);
        m_audio.setPaused(m_paused);
        return;
    }
    // 失败只记一次：syncAudio() 会随每次 updateSpec（改尺寸 / 帧率 / 音量）被调用，
    // 无声壁纸或没有音频设备时每次都重开设备会阻塞出帧线程。换文件或重新打开声音才重试。
    if (m_audioUnavailable)
    {
        return;
    }
    QString error;
    if (!m_audio.start(m_videoPath, m_spec.audioVolume, &error))
    {
        // 没有音轨 / 没有音频设备：静默降级，出帧照常
        qCInfo(lcFrameProducer).noquote() << "wallpaper audio unavailable:" << error;
        m_audioUnavailable = true;
        return;
    }
    m_audio.setPaused(m_paused);
}

bool FrameProducer::openScene(const wallpaper::SceneSource& source,
                              wallpaper::WallpaperErrorCode* code, QString* error)
{
    if (!QFileInfo(source.projectDir).isDir())
    {
        *code = wallpaper::WallpaperErrorCode::SourceUnavailable;
        *error = QStringLiteral("场景项目目录不存在");
        return false;
    }
    // 作者内嵌的 MP4 优先：它就是作者想展示的完整画面，解码代价也比实时渲染低
    QString diagnostics;
    const std::optional<QString> embedded = extractEmbeddedVideo(source, m_cacheDir, &diagnostics);
    if (!diagnostics.isEmpty())
    {
        qCDebug(lcFrameProducer).noquote() << diagnostics;
    }
    if (embedded.has_value())
    {
        if (openVideo(*embedded, error))
        {
            return true;
        }
        qCWarning(lcFrameProducer).noquote() << "embedded video failed:" << *error;
    }
    // 纹理只需覆盖输出尺寸：超过它的封装大图按比例缩小后解码，省解码时间与显存
    applySceneTextureLimit();
    if (!m_renderer.open(source, m_spec.backend, error))
    {
        *code = wallpaper::WallpaperErrorCode::BackendUnavailable;
        return false;
    }
    m_mode = Mode::Scene;
    m_sceneSource = source;
    m_rendererRebuilds = 0;
    // 是否持续出帧交给渲染器判断：图层用了 GIF 动画纹理，或至少一个成功规划的 effect 引用
    // `g_Time` 时为 true；false（静态场景）时只出这一帧
    m_animated = m_renderer.isAnimated();
    const std::optional<wallpaper::RenderBackendKind> kind = m_renderer.backend();
    m_backend = kind.has_value() ? wallpaper::renderBackendKindKey(*kind) : QString();
    return true;
}

void FrameProducer::applySceneTextureLimit()
{
    wallpaper::PlaybackSpec native = m_spec;
    native.blur = 0;
    m_renderer.setTextureSizeLimit(wallpaper::backdropFrameSize(native));
}

bool FrameProducer::openWriter(const wallpaper::SurfaceInfo& surface, QString* error)
{
    m_writer.reset();
    if (surface.frameSize != wallpaper::backdropFrameSize(m_spec))
    {
        *error = QStringLiteral("共享内存尺寸与播放参数不符");
        return false;
    }
    m_writer = ipc::SharedFrameWriter::open(surface.mappingName, surface.frameSize,
                                            surface.generation, error);
    return m_writer.has_value();
}

void FrameProducer::applySpec(const wallpaper::PlaybackSpec& spec,
                              const wallpaper::SurfaceInfo& surface)
{
    m_spec = spec;
    if (m_mode == Mode::None)
    {
        return;
    }
    QString error;
    if (!openWriter(surface, &error))
    {
        fail(wallpaper::WallpaperErrorCode::SurfaceInvalid, error);
        return;
    }
    if (surface.frameSize != m_frameSize)
    {
        m_frameSize = surface.frameSize;
        if (m_mode == Mode::Video)
        {
            m_decoder.setTargetSize(m_frameSize);
        }
    }
    // 新映射是空的：补一帧，暂停中或静态场景也能拿到新尺寸的画面。
    // 同 openSource()：非阻塞回读晚一拍，补第二次才能取到刚提交的那一帧
    if (produce(true))
    {
        produce(true);
        updateTimer();
    }
    // 音轨跟着 spec 走：开关、音量变化都在这里落地
    syncAudio();
}

void FrameProducer::setPaused(bool paused)
{
    if (m_paused == paused)
    {
        return;
    }
    qCInfo(lcFrameProducer) << "setPaused" << paused << "mode" << static_cast<qint32>(m_mode);
    m_paused = paused;
    m_audio.setPaused(paused);
    if (paused)
    {
        m_playedBeforeMs += m_clock.isValid() ? m_clock.elapsed() : 0;
        m_clock.invalidate();
    }
    else
    {
        m_clock.start();
    }
    updateTimer();
}

void FrameProducer::closeSource()
{
    m_timer->stop();
    // 环里的共享纹理与 NT 句柄必须随来源一起释放，否则会一直钉住设备与显存
    m_ring.destroy();
    m_ringProxiesReady = false;
    m_sceneRingReady = false;
    m_sceneRingGeneration = -1;
    m_sceneWindowDisabled = false;
    m_audio.stop();
    m_audioUnavailable = false;
    m_videoPath.clear();
    m_decoder.close();
    m_renderer.close();
    m_sceneSource = wallpaper::SceneSource{};
    m_rendererRebuilds = 0;
    m_writer.reset();
    m_mode = Mode::None;
    m_animated = false;
    m_firstFrameSent = false;
    m_backend.clear();
}

std::optional<QImage> FrameProducer::nextSceneFrame(QString* error)
{
    std::optional<QImage> frame = m_renderer.render(m_frameSize, playedMs(), error);
    // 设备丢失后渲染器之后每次都失败：换一个新实例重新打开同一场景，次数有上限
    while (!frame.has_value() && m_rendererRebuilds < kMaxRendererRebuilds)
    {
        ++m_rendererRebuilds;
        qCWarning(lcFrameProducer).noquote()
            << "scene render failed, rebuilding renderer" << m_rendererRebuilds << ":" << *error;
        m_renderer = wallpaper::scene::SceneRenderer();
        applySceneTextureLimit();
        if (!m_renderer.open(m_sceneSource, m_spec.backend, error))
        {
            continue;
        }
        frame = m_renderer.render(m_frameSize, playedMs(), error);
    }
    return frame;
}

qint64 FrameProducer::playedMs() const
{
    return m_playedBeforeMs + (m_clock.isValid() ? m_clock.elapsed() : 0);
}

bool FrameProducer::canTick() const
{
    // 窗口呈现写共享纹理环，不需要共享内存写端；像素路径仍然要有写端才能出帧
    const bool windowMode = (m_mode == Mode::Video || m_mode == Mode::Scene) &&
                            m_spec.presentMode == wallpaper::BackdropPresentMode::Window;
    return m_mode != Mode::None && m_animated && !m_paused && (windowMode || m_writer.has_value());
}

qint64 FrameProducer::pacerNowUs() const
{
    // 用纳秒计时换算成微秒：毫秒精度下 `waitAfter` 只能拿到截断值，节拍会落在 33ms 而不是
    // 4 个刷新周期的 33.333ms（实测帧间距 32.44ms），累积起来就是 vsync 相位漂移
    return m_pacerClock.isValid() ? m_pacerClock.nsecsElapsed() / 1000 : 0;
}

void FrameProducer::updateTimer()
{
    if (!canTick())
    {
        qCInfo(lcFrameProducer) << "updateTimer: cannot tick, mode" << static_cast<qint32>(m_mode)
                                << "animated" << m_animated << "paused" << m_paused << "writer"
                                << m_writer.has_value() << "present"
                                << QString::fromLatin1(
                                       wallpaper::backdropPresentModeName(m_spec.presentMode));
        m_timer->stop();
        return;
    }
    // 节拍器跟着 spec 的帧率上限走；每次重新起表都从当前时刻对齐，避免上一次暂停的旧相位
    syncPresentMode();
    m_publishPacer.setMaxFps(m_spec.maxFps);
    m_publishPacer.setDisplayRefreshHz(m_spec.displayRefreshHz);
    m_publishPacer.align(pacerNowUs());
    m_timer->start(
        static_cast<qint32>(qCeil(static_cast<qreal>(m_publishPacer.intervalUs()) / 1000.0)));
}

void FrameProducer::armNextTick()
{
    if (!canTick())
    {
        // 本拍里来源已关闭 / 已暂停：不要再排下一拍
        return;
    }
    // 等待时间向上取整到毫秒：宁可晚一点点（绝对截止时刻会把误差吸收掉），也不要提前
    const qint64 waitUs = m_publishPacer.waitAfter(pacerNowUs());
    const qint32 waitMs = static_cast<qint32>(qMax<qint64>(1, (waitUs + 999) / 1000));
    m_timer->start(waitMs);
}

bool FrameProducer::advanceToNextFrame(bool force, QString* error)
{
    const qint64 target = playedMs();
    qint32 advanced = 0;
    while ((force && advanced == 0) || m_pacing.shouldAdvance(target, advanced))
    {
        if (!m_decoder.advance(error))
        {
            return false;
        }
        m_pacing.onAdvanced(m_decoder.pendingDurationMs());
        ++advanced;
    }
    if (advanced == 0)
    {
        return false;  // 本拍还没到下一帧的显示时间
    }
    if (m_pacing.shouldResync(target))
    {
        // 落后超过容差（机器卡顿、休眠唤醒）：不再逐帧补时间，直接把节奏位置对齐到墙钟。
        // 注意这里只是不再补偿——解码器仍按顺序往前解，画面内容已经落后于墙钟，之后按
        // 1.0 倍速继续播，此前累积的显示滞后不再追（不会出现慢放）
        qCDebug(lcFrameProducer).noquote()
            << "video lag resync:" << m_pacing.positionMs() << "->" << target;
        m_pacing.resyncTo(target);
    }
    return true;
}

std::optional<QImage> FrameProducer::nextVideoFrame(bool force, QString* error)
{
    if (!advanceToNextFrame(force, error))
    {
        return std::nullopt;
    }
    // 只对这一帧做缩放 + 回读：这是整条链路唯一的重活（4K 约 11~22 ms）
    const std::optional<wallpaper::media::DecodedFrame> frame = m_decoder.takePending(error);
    if (!frame.has_value())
    {
        return std::nullopt;
    }
    return frame->image;
}

std::vector<void*> FrameProducer::textureHandles(void* targetProcess)
{
    return m_ring.duplicateHandlesInto(targetProcess);
}

void FrameProducer::syncPresentMode()
{
    // 视频与场景的窗口呈现方式都用共享纹理环；其余情况把环放掉，别让它继续占着显存与 NT 句柄
    const bool windowCapable = (m_mode == Mode::Video || m_mode == Mode::Scene) &&
                               m_spec.presentMode == wallpaper::BackdropPresentMode::Window;
    if (!windowCapable)
    {
        m_ring.destroy();
        m_ringProxiesReady = false;
        m_sceneRingReady = false;
        m_sceneRingGeneration = -1;
    }
}

bool FrameProducer::produceToWindow(bool force, QString* error)
{
    const bool sceneMode = m_mode == Mode::Scene;
    ID3D11Device* device = m_decoder.hardwareDevice();
    if (!sceneMode && device == nullptr)
    {
        // 软解路径没有可共用的设备：回退像素路径
        return false;
    }
    const qint32 ringGenerationBefore = m_ring.generation();
    // 环在开流阶段就建好了；尺寸变化后会在这里按新尺寸重建
    if (!m_ring.create(m_frameSize, 3))
    {
        qCWarning(lcFrameProducer) << "produceToWindow: ring create failed for" << m_frameSize;
        return false;
    }
    if (m_ring.generation() != ringGenerationBefore)
    {
        // 刚建好或刚重建：代理纹理与场景导入目标都随重建一起作废
        m_ringProxiesReady = false;
        m_sceneRingReady = false;
    }
    if (sceneMode)
    {
        return produceSceneToRing();
    }
    if (!m_ringProxiesReady)
    {
        if (!m_ring.attachProxies(device))
        {
            qCWarning(lcFrameProducer) << "produceToWindow: ring proxies failed for" << m_frameSize;
            return false;
        }
        m_ringProxiesReady = true;
        // 代理就绪句柄才可用：把新尺寸与新代号告诉 dock（句柄由会话另行复制发送）
        emit textureRingReady(m_ring.frameSize(), m_ring.generation());
    }
    const bool advanced = advanceToNextFrame(force, error);
    if (!advanced)
    {
        // 本拍还没到下一帧的显示时间：不算失败，也不写环
        return error != nullptr && error->isEmpty();
    }
    // 写进共享纹理环：先按 keyed mutex 拿到可写的那张，写完再释放并推进可读下标
    qint32 slot = -1;
    ID3D11Texture2D* target = m_ring.beginWrite(&slot);
    if (target == nullptr)
    {
        // 对端正持有要写的那张：跳过这一帧，下一拍继续
        return true;
    }
    m_decoder.lockDevice();
    const std::optional<wallpaper::media::DecodedFrame> frame =
        m_decoder.takePendingInto(target, error);
    m_decoder.unlockDevice();
    m_ring.endWrite(slot);
    if (!frame.has_value())
    {
        // 这一帧没写进环：不能通知 dock 取用，否则它会把环里的旧画面当成新帧
        qCWarning(lcFrameProducer)
            << "produceToWindow: takePendingInto failed" << (error != nullptr ? *error : QString());
        return error != nullptr && error->isEmpty();
    }
    // 通知 dock 取用这一帧（环下标 + 环代号）；句柄已由 wallpaper.textureHandles 交付
    emit frameTexture(slot, m_ring.generation());
    if (!m_firstFrameSent)
    {
        m_firstFrameSent = true;
        emit firstFrame(m_animated, m_backend);
    }
    return true;
}

bool FrameProducer::produceSceneToRing()
{
    if (m_sceneWindowDisabled)
    {
        // 本来源内已经判定窗口呈现不可用：让调用方走像素路径
        return false;
    }
    if (!m_sceneRingReady || m_sceneRingGeneration != m_ring.generation())
    {
        // 环刚建好/重建：把每张纹理的 NT 句柄交给渲染器导入成 Vulkan 目标
        QList<void*> handles;
        const qint32 count = m_ring.textureCount();
        handles.reserve(count);
        for (qint32 index = 0; index < count; ++index)
        {
            handles.append(m_ring.sharedHandle(index));
        }
        QString prepareError;
        if (!m_renderer.prepareExternalTargets(handles, m_frameSize, &prepareError))
        {
            // 驱动不支持导入或句柄无效：错误留空，让 produce() 回退像素路径
            qCWarning(lcFrameProducer).noquote()
                << "produceToWindow: scene external targets unavailable:" << prepareError;
            m_sceneWindowDisabled = true;
            return false;
        }
        m_sceneRingReady = true;
        m_sceneRingGeneration = m_ring.generation();
        emit textureRingReady(m_ring.frameSize(), m_ring.generation());
    }
    const qint32 slot = wallpaper::nextRingIndex(m_ring.currentIndex(), m_ring.textureCount());
    if (slot < 0)
    {
        return true;
    }
    if (!m_ring.acquireForWrite(slot))
    {
        // 对端正持有这一张：跳过本轮，下一拍再写
        return true;
    }
    // Vulkan 直接渲染进这一张：完成即代表 GPU 写完，随后通知 dock 取用
    QString renderError;
    if (!m_renderer.renderToExternal(slot, playedMs(), &renderError))
    {
        m_ring.releaseAfterWrite(slot);
        // 渲染失败（设备丢失等）不关掉整条壁纸：本来源内回退像素路径
        qCWarning(lcFrameProducer).noquote()
            << "produceToWindow: scene render failed, falling back to pixels:" << renderError;
        m_sceneWindowDisabled = true;
        m_sceneRingReady = false;
        m_sceneRingGeneration = -1;
        return false;
    }
    m_ring.releaseAfterWrite(slot);
    m_ring.publish(slot);
    emit frameTexture(slot, m_ring.generation());
    if (!m_firstFrameSent)
    {
        m_firstFrameSent = true;
        emit firstFrame(m_animated, m_backend);
    }
    return true;
}

bool FrameProducer::produce(bool force)
{
    const bool windowMode = (m_mode == Mode::Video || m_mode == Mode::Scene) &&
                            m_spec.presentMode == wallpaper::BackdropPresentMode::Window;
    if (m_mode == Mode::None || (!windowMode && !m_writer.has_value()))
    {
        return false;
    }
    // 窗口呈现：解码 → GPU 缩放到环纹理，不回读也不发共享内存
    if (windowMode)
    {
        QString windowError;
        if (produceToWindow(force, &windowError))
        {
            return true;
        }
        if (!windowError.isEmpty())
        {
            fail(wallpaper::WallpaperErrorCode::DecodeFailed, windowError);
            return false;
        }
        // 空错误表示窗口呈现不可用：本拍按像素路径继续，保证画面不黑
        syncPresentMode();
    }

    QString error;
    std::optional<QImage> frame;
    if (m_mode == Mode::Video)
    {
        frame = nextVideoFrame(force, &error);
        if (!frame.has_value())
        {
            if (error.isEmpty())
            {
                return true;  // 本拍还没到下一帧的显示时间
            }
            fail(wallpaper::WallpaperErrorCode::DecodeFailed, error);
            return false;
        }
    }
    else
    {
        frame = nextSceneFrame(&error);
        if (!frame.has_value())
        {
            fail(wallpaper::WallpaperErrorCode::BackendUnavailable, error);
            return false;
        }
    }

    if (frame->size() != m_frameSize || !m_writer->publish(*frame))
    {
        // 尺寸刚变化时解码器可能还在出旧尺寸的帧：丢掉这一帧，等下一拍
        qCDebug(lcFrameProducer) << "frame dropped" << frame->size() << "expected" << m_frameSize;
        return true;
    }
    if (!m_firstFrameSent)
    {
        m_firstFrameSent = true;
        emit firstFrame(m_animated, m_backend);
    }
    // 发布成功就通知 dock 取帧：消费端不再按固定周期轮询，相位碰撞从根上消失。
    // 序号取自写端（与共享内存头的 published 一致），dock 侧可以只对更新的帧重绘
    emit framePublished(m_writer->sequence());
    return true;
}

void FrameProducer::fail(wallpaper::WallpaperErrorCode code, const QString& message)
{
    qCWarning(lcFrameProducer).noquote() << "wallpaper failed:" << message;
    closeSource();
    emit failed(wallpaper::wallpaperErrorCodeKey(code), message, true);
}
}  // namespace my_dock::wallpaperhost
