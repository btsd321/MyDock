/**
 * @file   RemoteBackdropPlayer.hpp
 * @brief  远程背景播放器：视频 / 场景交给壁纸辅助进程出帧，dock 从共享内存取最新帧。
 *
 * @details
 * - 共享内存由本类创建（`ipc::SharedFrameReader::create`），名字由每次随机的令牌派生，
 *   只经已握手的管道随 `wallpaper.open` / `wallpaper.updateSpec` 的 `surface` 参数下发；
 * - 帧尺寸或模糊变化导致 `backdropFrameSize(spec)` 变化时重建映射、generation 加一，
 *   随 `wallpaper.updateSpec` 下发；尺寸没变只下发 spec（帧率等）；
 * - 辅助进程懒启动：`start()` 调 `WallpaperHostLink::ensureStarted()`，握手完成后才发
 *   `wallpaper.open`；辅助进程重启后自动重发 `wallpaper.open`（带新的映射）；
 * - 失败：辅助进程 `GaveUp`、`wallpaper.error` 且 `fatal`、`wallpaper.open` 被拒时
 *   `hasFailed()` 为 true，调用方回退到下一级来源；失败后 pause / resume / updateSpec
 *   都不再向宿主发命令（共享内存已释放）。
 *
 * 监督者经 `WallpaperHostLink` 接口注入：生产代码用 `WallpaperHostSupervisor`，
 * 用例注入假实现，不拉起真实进程。
 *
 * @note 全部成员函数只在 GUI 线程调用。
 */
#pragma once

#include <QMetaObject>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <optional>

#include "ipc/SharedFrameBuffer.hpp"
#include "wallpaper/client/WallpaperHostLink.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"
#include "wallpaper/common/types/BackdropPlayer.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaper
{
/**
 * @brief 生成一个随机的共享内存名（`Local\my_dock-wallpaper-fb-<128 位十六进制>`）。
 * @return 映射名；每次调用都不同。
 */
QString randomSharedFrameMappingName();

/**
 * @brief 远程背景播放器。
 */
class RemoteBackdropPlayer final : public BackdropPlayer
{
public:
    /**
     * @brief 构造播放器（不拉起进程）。
     * @param descriptor 壁纸描述（视频或场景）。
     * @param link 辅助进程链路；生命周期长于本播放器。
     */
    RemoteBackdropPlayer(WallpaperDescriptor descriptor, WallpaperHostLink* link);

    /// @brief 析构：发 `wallpaper.close`（链路就绪时）并释放共享内存。
    ~RemoteBackdropPlayer() override;

    RemoteBackdropPlayer(const RemoteBackdropPlayer&) = delete;
    RemoteBackdropPlayer& operator=(const RemoteBackdropPlayer&) = delete;

    /**
     * @brief 创建共享内存并懒启动辅助进程；握手后发 `wallpaper.open`。
     * @param spec 播放参数。
     * @param error 失败原因，可为 nullptr。
     * @return 帧尺寸无效、链路已放弃或共享内存创建失败返回 false。
     */
    bool start(const PlaybackSpec& spec, QString* error) override;

    /**
     * @brief 把宿主链路的信号接到本播放器。
     */
    void connectLinkSignals();

    /**
     * @brief 更新播放参数：帧尺寸变化时重建共享内存。
     * @param spec 播放参数。
     */
    void updateSpec(const PlaybackSpec& spec) override;

    /// @brief 发 `wallpaper.pause`（已失败时为空操作）。
    void pause() override;

    /// @brief 发 `wallpaper.resume`（已失败时为空操作）。
    void resume() override;

    /// @brief 以 `wallpaper.firstFrame` 的 animated 为准；之前按来源种类预估。
    bool isAnimated() const override;

    /**
     * @brief 是否已失败。
     * @param error 失败原因，可为 nullptr。
     * @return 链路放弃、致命错误或 open 被拒返回 true。
     */
    bool hasFailed(QString* error) const override;

    /**
     * @brief 从共享内存取比上次更新的帧。
     * @return 新帧；没有返回 `nullopt`。
     */
    std::optional<QImage> takeFrame() override;

    /**
     * @brief 注册「宿主又发布了一帧」回调。
     * @param callback 回调（GUI 线程）；为空表示取消。
     * @note 对应辅助进程的 `wallpaper.frameReady` 事件；未注册时调用方只能自己轮询 `takeFrame()`。
     */
    void setFrameReadyCallback(FrameReadyCallback callback) override;

    /**
     * @brief 注册「宿主交付共享纹理句柄」回调。
     * @param callback 回调（GUI 线程）；为空表示取消。
     * @note 对应辅助进程的 `wallpaper.textureHandles` 事件，只在窗口呈现方式下触发；未注册时
     *       句柄事件被丢弃。
     */
    void setTextureHandlesCallback(TextureHandlesCallback callback) override;

    /**
     * @brief 注册「共享纹理环里写好了一帧」回调。
     * @param callback 回调（GUI 线程）；为空表示取消。
     * @note 对应辅助进程的 `wallpaper.frameTexture` 事件，只在窗口呈现方式下触发；未注册时
     *       事件被丢弃。
     */
    void setFrameTextureCallback(FrameTextureCallback callback) override;

private:
    /**
     * @brief 按帧尺寸重建共享内存（generation 加一）。
     * @param frameSize 帧尺寸。
     * @param error 失败原因。
     * @return 成功返回 true。
     */
    bool recreateSurface(const QSize& frameSize, QString* error);

    /// @brief 当前共享内存的描述（下发用）。
    SurfaceInfo surfaceInfo() const;

    /// @brief 链路就绪后发 `wallpaper.open`（暂停中则随后发 pause）。
    void sendOpen();

    /**
     * @brief 记一次失败。
     * @param reason 原因。
     */
    void markFailed(const QString& reason);

    WallpaperDescriptor m_descriptor;                    ///< 壁纸描述
    WallpaperHostLink* m_link{nullptr};                  ///< 辅助进程链路（不持有）
    PlaybackSpec m_spec;                                 ///< 当前输出参数
    FrameReadyCallback m_frameReadyCallback;             ///< 宿主发布新帧时的回调（可空）
    TextureHandlesCallback m_textureHandlesCallback;     ///< 共享纹理句柄就绪（可空）
    FrameTextureCallback m_frameTextureCallback;         ///< 共享纹理写好像素（可空）
    QMetaObject::Connection m_frameReadyConnection;      ///< 宿主 frameReady 事件
    QMetaObject::Connection m_textureHandlesConnection;  ///< 宿主 textureHandles 事件
    QMetaObject::Connection m_frameTextureConnection;    ///< 宿主 frameTexture 事件
    std::optional<ipc::SharedFrameReader> m_reader;      ///< 共享内存读端
    quint32 m_generation{0};                             ///< 最近一次映射的代号
    bool m_started{false};                               ///< 是否已 start
    bool m_opened{false};                                ///< 当前连接上是否已发过 open
    bool m_paused{false};                                ///< 是否处于暂停
    bool m_animated{true};                               ///< 是否持续出帧
    bool m_failed{false};                                ///< 是否已失败
    QString m_failure;                                   ///< 失败原因
    QMetaObject::Connection m_readyConnection;           ///< 链路 ready
    QMetaObject::Connection m_gaveUpConnection;          ///< 链路 gaveUp
    QMetaObject::Connection m_firstFrameConnection;      ///< 辅助进程 firstFrame
    QMetaObject::Connection m_errorConnection;           ///< 辅助进程 error
    QMetaObject::Connection m_requestConnection;         ///< 请求失败
};
}  // namespace my_dock::wallpaper
