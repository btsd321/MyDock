/**
 * @file   FrameProducer.hpp
 * @brief  壁纸辅助进程的出帧器：在工作线程里解码视频 / 渲染场景并写入共享内存。
 *
 * @details
 * 本类在 `WallpaperHostSession` 创建的 `QThread` 里运行（`moveToThread`），所有公开槽都由
 * GUI 线程经 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 调用：
 * - `openSource()`：打开来源（视频走 `VideoDecoder`；场景先找作者内嵌 MP4，找不到再用
 *   `SceneRenderer`）、打开共享内存写端，并立即出第一帧、发 `firstFrame()`；
 * - 之后每次发布成功都会发 `framePublished(sequence)`：dock 收到就取帧，不再按固定周期
 *   轮询共享内存（`applySpec()` 补出的那一帧同样会发）；
 * - `applySpec()`：输出参数变化，按新的 `SurfaceInfo` 重开写端；尺寸变化时调整解码 / 渲染尺寸，
 *   并补出一帧（静态场景、暂停中的来源也能拿到新尺寸的画面）；
 * - `setPaused()`：暂停时停掉出帧定时器与播放时钟，恢复时接着播；
 * - `closeSource()`：释放解码器、渲染器与写端。
 *
 * 节拍：间隔由 `PublishPacer` 给出，优先取「整数个显示刷新周期」（120Hz 下 30fps = 33333µs，
 * 而不是 33ms）。出帧定时器是单次触发，每拍结束后按绝对截止时刻排下一拍（只等
 * 「截止时刻 − 现在」，微秒精度；单拍耗时被下一次等待吸收；越过截止时刻则重新对齐，
 * 不连发补拍），arm 给 `QTimer`
 * 时向上取整到毫秒。视频按「墙钟位置」取帧：每拍把解码推进到当前播放时间，
 * **只把该显示的那一帧**缩放 + 回读，因此每拍至多回读一次（本拍还没到下一帧的显示时间时
 * 一次都不回读）；60fps 素材在 30fps 输出下要跨两帧，被跨过的那帧只花解码的 0.2 ms。
 * 静态场景（`SceneRenderer::isAnimated()` 为 false）只出一帧，之后不再启动定时器。
 *
 * @note 失败经 `failed()` 上报：`fatal` 为 true 时来源已被关闭，dock 应回退到下一级来源。
 */
#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <optional>
#include <vector>

#include "ipc/SharedFrameBuffer.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"
#include "wallpaper/media/VideoDecoder.hpp"
#include "wallpaper/media/VideoPacing.hpp"
#include "wallpaper/scene/SceneRenderer.hpp"
#include "wallpaperhost/AudioChannel.hpp"
#include "wallpaperhost/BackdropTextureRing.hpp"
#include "wallpaperhost/PublishPacer.hpp"

class QTimer;

namespace my_dock::wallpaperhost
{
/// 同一场景里渲染器设备丢失后允许重建的次数；超过即上报 `backend_unavailable`。
inline constexpr qint32 kMaxRendererRebuilds = 3;

/**
 * @brief 工作线程里的出帧器。
 */
class FrameProducer final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造出帧器（在 GUI 线程构造，随后 moveToThread）。
     * @param cacheDir 场景内嵌视频的缓存目录。
     * @param parent 父对象；要移动到工作线程时必须为 nullptr。
     */
    explicit FrameProducer(QString cacheDir, QObject* parent = nullptr);

    ~FrameProducer() override;

    Q_DISABLE_COPY(FrameProducer)

    /**
     * @brief 打开来源并出第一帧。
     * @param descriptor 壁纸描述（不可信：路径由本函数校验）。
     * @param spec 播放参数。
     * @param surface 共享内存描述（尺寸已由调用方核对为 `backdropFrameSize(spec)`）。
     */
    void openSource(const wallpaper::WallpaperDescriptor& descriptor,
                    const wallpaper::PlaybackSpec& spec, const wallpaper::SurfaceInfo& surface);

    /**
     * @brief 更新输出参数与共享内存。
     * @param spec 新参数。
     * @param surface 新的共享内存描述。
     */
    void applySpec(const wallpaper::PlaybackSpec& spec, const wallpaper::SurfaceInfo& surface);

    /**
     * @brief 暂停或恢复出帧。
     * @param paused true 暂停。
     */
    void setPaused(bool paused);

    /// @brief 关闭当前来源；没有来源时为空操作。
    void closeSource();

    /**
     * @brief 把共享纹理环的句柄复制进目标进程。
     * @param targetProcess 目标进程句柄（需 `PROCESS_DUP_HANDLE`）。
     * @return 目标进程内有效的句柄；环未创建或复制失败返回空。
     */
    std::vector<void*> textureHandles(void* targetProcess);

signals:
    /**
     * @brief 第一帧已发布到共享内存。
     * @param animated 是否会持续出新帧。
     * @param backend 出帧后端（`video` / `vulkan` / `opengl`）。
     */
    void firstFrame(bool animated, QString backend);

    /**
     * @brief 又发布了一帧（含第一帧）。
     * @param sequence 帧序号（与共享内存头里的 `published` 序号一致；同一块映射内单调递增，
     *        帧尺寸 / 模糊变化重建映射后会从新映射头的序号重新起算）。
     * @note dock 收到这个事件就去取帧，因此不再需要按固定周期轮询共享内存 ——
     *       这是「生产端通知、消费端取帧」的跨进程版本（对应 mpv 的 render update callback）。
     */
    void framePublished(quint64 sequence);

    /// @brief 共享纹理环建好/重建好了。
    /// @param frameSize 帧尺寸。
    /// @param generation 环代号。
    void textureRingReady(QSize frameSize, qint32 generation);

    /// @brief 共享纹理环里写好了一帧。
    /// @param index 当前可读的环下标。
    /// @param generation 环代号（重建后递增）。
    void frameTexture(qint32 index, qint32 generation);

    /**
     * @brief 出错。
     * @param code 错误码线上字符串。
     * @param message 可读说明（只进日志）。
     * @param fatal true 表示来源已关闭、不会再出帧。
     */
    void failed(QString code, QString message, bool fatal);

private:
    /// @brief 当前出帧方式。
    enum class Mode : qint32
    {
        None = 0,   ///< 没有来源
        Video = 1,  ///< VideoDecoder
        Scene = 2   ///< SceneRenderer
    };

    /**
     * @brief 打开视频文件。
     * @param path 视频绝对路径。
     * @param error 失败原因。
     * @return 成功返回 true。
     */
    bool openVideo(const QString& path, QString* error);

    /**
     * @brief 按当前 spec 打开 / 更新 / 关闭音轨通道。
     * @note 只在视频来源下有效；失败只记日志（这个壁纸没有声音），不影响出帧。
     */
    void syncAudio();

    /**
     * @brief 打开场景（先找内嵌视频，再用场景渲染器）。
     * @param source 场景来源。
     * @param code 失败时写错误码。
     * @param error 失败原因。
     * @return 成功返回 true。
     */
    bool openScene(const wallpaper::SceneSource& source, wallpaper::WallpaperErrorCode* code,
                   QString* error);

    /**
     * @brief 给渲染器设纹理解码上限：按「不降采样的输出尺寸」算，与模糊强度无关。
     * @note 模糊强度改变的是输出帧尺寸；上限若跟着帧尺寸走，滑杆调小后场景会一直用旧的低
     *       分辨率纹理（`SceneRenderer` 只在 `open()` 时解码），所以这里取 blur = 0 的帧尺寸。
     */
    void applySceneTextureLimit();

    /**
     * @brief 按共享内存描述打开写端。
     * @param surface 共享内存描述。
     * @param error 失败原因。
     * @return 成功返回 true。
     */
    bool openWriter(const wallpaper::SurfaceInfo& surface, QString* error);

    /**
     * @brief 出一帧并发布（第一帧额外发 `firstFrame()`，每次发布成功都发 `framePublished()`）。
     * @param force true 时视频也必须产出一帧（不按墙钟跳过）。
     * @return 发布成功或本拍无需新帧返回 true；出错返回 false（已上报并关闭来源）。
     */
    bool produce(bool force);

    /// @brief 按当前 spec 决定是否启用窗口呈现；不用共享纹理环时把环释放掉。
    void syncPresentMode();

    /**
     * @brief 按墙钟把解码推进到下一帧要显示的时间。
     * @param force 是否强制推进至少一帧。
     * @param error 失败原因。
     * @return 已推进返回 true；本拍还没到下一帧返回 false（`error` 为空）。
     */
    bool advanceToNextFrame(bool force, QString* error);

    /**
     * @brief 窗口呈现：解码 → GPU 缩放到共享纹理环的那一张，然后通知 dock 取用（不回读）。
     * @param force 是否强制推进到下一帧。
     * @param error 失败原因。
     * @return 已写进环（或本拍还没到下一帧）返回 true；不可用返回 false（调用方回退）。
     */
    bool produceToWindow(bool force, QString* error);

    /**
     * @brief 场景的窗口呈现：Vulkan 直接渲染进环纹理，不回读。
     * @return 成功（含「本轮没有可写槽」）返回 true；渲染不可用返回 false，调用方回退像素路径。
     */
    bool produceSceneToRing();

    /**
     * @brief 视频：推进到当前播放时间，并只回读该显示的那一帧。
     * @param force true 时至少解一帧。
     * @param error 失败原因。
     * @return 帧；本拍没有新帧或出错返回 `nullopt`（出错时 error 非空）。
     */
    std::optional<QImage> nextVideoFrame(bool force, QString* error);

    /**
     * @brief 场景：渲染一帧；设备丢失时重建渲染器后再试（次数受 `kMaxRendererRebuilds` 限制）。
     * @param error 失败原因。
     * @return 帧；重建次数用尽或重建失败返回 `nullopt`。
     */
    std::optional<QImage> nextSceneFrame(QString* error);

    /// @brief 当前播放时间（毫秒，暂停不计）。
    qint64 playedMs() const;

    /// @brief 现在是否可以继续出帧（定时器该不该跑）。
    /// @return 有来源、会持续出帧、未暂停，且「像素路径有写端 / 窗口呈现方式不需要写端」时
    ///         返回 true。
    bool canTick() const;

    /// @brief 按当前状态启动或停止定时器。
    void updateTimer();

    /// @brief 节拍器用的单调微秒时刻（不受系统时间调整影响）。
    /// @return 自本对象构造起经过的微秒数。
    qint64 pacerNowUs() const;

    /// @brief 一拍结束后按绝对截止时刻排下一拍（已停用或静态场景时为空操作）。
    void armNextTick();

    /**
     * @brief 上报失败并关闭来源。
     * @param code 错误码。
     * @param message 说明。
     */
    void fail(wallpaper::WallpaperErrorCode code, const QString& message);

    QString m_cacheDir;                          ///< 内嵌视频缓存目录
    QTimer* m_timer{nullptr};                    ///< 出帧定时器（单次触发，随本对象进入工作线程）
    PublishPacer m_publishPacer;                 ///< 发帧节拍（绝对截止时刻，误差不累积）
    Mode m_mode{Mode::None};                     ///< 当前出帧方式
    wallpaper::media::VideoDecoder m_decoder;    ///< 视频解码器
    BackdropTextureRing m_ring;                  ///< 窗口呈现方式下的共享纹理环
    bool m_ringProxiesReady{false};              ///< 环的代理纹理是否已在解码器设备上打开
    bool m_sceneRingReady{false};                ///< 场景的外部输出目标是否已按当前环准备好
    qint32 m_sceneRingGeneration{-1};            ///< 场景目标对应的环代号
    bool m_sceneWindowDisabled{false};           ///< 场景窗口呈现失败过：本来源内回退像素路径
    wallpaper::scene::SceneRenderer m_renderer;  ///< 场景渲染器
    wallpaper::SceneSource m_sceneSource;        ///< 当前场景（设备丢失后重建渲染器用）
    qint32 m_rendererRebuilds{0};                ///< 当前场景已重建渲染器的次数
    std::optional<ipc::SharedFrameWriter> m_writer;  ///< 共享内存写端
    wallpaper::PlaybackSpec m_spec;                  ///< 当前播放参数
    QSize m_frameSize;                               ///< 当前帧尺寸
    QString m_backend;                               ///< firstFrame 上报的后端
    QString m_videoPath;                             ///< 当前视频文件（音轨按它打开）
    AudioChannel m_audio;                            ///< 壁纸音轨（失败不影响出帧）
    bool m_audioUnavailable{false};                  ///< 本次来源的音频打不开过：不再反复重试
    bool m_animated{false};                          ///< 是否持续出帧
    bool m_paused{false};                            ///< 是否暂停
    bool m_firstFrameSent{false};                    ///< 是否已发过 firstFrame
    QElapsedTimer m_clock;                           ///< 播放时钟（暂停时不计）
    QElapsedTimer m_pacerClock;                      ///< 发帧节拍的单调时钟
    qint64 m_playedBeforeMs{0};                      ///< 本次计时之前累计的播放毫秒数
    wallpaper::media::VideoPacing m_pacing;          ///< 视频解码位置与单拍推进决策
};
}  // namespace my_dock::wallpaperhost
