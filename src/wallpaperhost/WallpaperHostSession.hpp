/**
 * @file   WallpaperHostSession.hpp
 * @brief  壁纸辅助进程的会话：把 `wallpaper.*` 请求转给工作线程里的出帧器，把出帧事件推回 dock。
 *
 * @details
 * - 请求在 GUI 线程解码与校验：描述符、播放参数、共享内存描述都按 `WallpaperProtocol` 的规则
 *   解码，共享内存尺寸必须等于 `backdropFrameSize(spec)`，不符即回 `invalid_params`；
 * - 校验通过后经 `Qt::QueuedConnection` 交给 `FrameProducer`（运行在本类创建的 `QThread` 里），
 *   请求立即回成功响应，实际结果由事件 `wallpaper.firstFrame` / `wallpaper.error` 给出；
 *   此后每发布一帧还会发一条 `wallpaper.frameReady`（只带 `sequence`，只起「叫醒」dock
 * 取帧的作用）；
 * - `wallpaper.open` 的结果 `{animated}` 是按来源种类给出的预期值（视频为 true、场景为 false），
 *   dock 以 `wallpaper.firstFrame` 的 `animated` 为准。
 *
 * @note 全部公开方法只在 GUI 线程调用；析构时停止并等待工作线程结束。
 */
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QThread>
#include <QtGlobal>

#include "ipc/ChildConnection.hpp"

namespace my_dock::wallpaperhost
{
class FrameProducer;

/**
 * @brief 辅助进程会话。
 */
class WallpaperHostSession final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造会话并启动工作线程。
     * @param cacheDir 场景内嵌视频的缓存目录。
     * @param parent 父对象。
     */
    explicit WallpaperHostSession(const QString& cacheDir, QObject* parent = nullptr);

    /// @brief 停止工作线程（先关闭来源，再退出事件循环并等待）。
    ~WallpaperHostSession() override;

    Q_DISABLE_COPY(WallpaperHostSession)

    /**
     * @brief 绑定连接：注入请求处理器，并把出帧事件转发给它。
     * @param connection 子进程连接；生命周期长于本会话。
     */
    void attach(ipc::ChildConnection* connection);

    /**
     * @brief 处理一条 dock → 宿主请求。
     * @param method 线上方法名。
     * @param params 请求参数（不可信）。
     * @return 响应。
     */
    ipc::Reply handleRequest(const QString& method, const QJsonObject& params);

    /**
     * @brief 环建好/重建时把复制进 dock 进程的句柄作为事件发出去。
     * @param frameSize 帧尺寸。
     * @param generation 环代号。
     */
    void onTextureRingReady(QSize frameSize, qint32 generation);

    /// @brief 关闭当前来源（收到 `host.shutdown` 或连接断开时调用，幂等）。
    void shutdown();

private:
    /**
     * @brief 处理 `wallpaper.open`。
     * @param params 请求参数。
     * @return 响应。
     */
    ipc::Reply handleOpen(const QJsonObject& params);

    /**
     * @brief 处理 `wallpaper.updateSpec`。
     * @param params 请求参数。
     * @return 响应。
     */
    ipc::Reply handleUpdateSpec(const QJsonObject& params);

    /**
     * @brief 把出帧器的失败转成 `wallpaper.error` 事件。
     * @param code 错误码。
     * @param message 说明。
     * @param fatal 是否不可恢复。
     */
    void onProducerFailed(const QString& code, const QString& message, bool fatal);

    /**
     * @brief 把出帧器的首帧转成 `wallpaper.firstFrame` 事件。
     * @param animated 是否持续出帧。
     * @param backend 后端。
     */
    void onProducerFirstFrame(bool animated, const QString& backend);

    /**
     * @brief 把出帧器每次发布的帧转成 `wallpaper.frameReady` 事件。
     * @param sequence 帧序号。
     */
    void onProducerFramePublished(quint64 sequence);

    QThread m_thread;                             ///< 出帧工作线程
    FrameProducer* m_producer{nullptr};           ///< 出帧器（属于工作线程，线程结束时删除）
    ipc::ChildConnection* m_connection{nullptr};  ///< 到 dock 的连接（不持有）
    bool m_opened{false};                         ///< 是否已打开过来源
    bool m_shutDown{false};                       ///< 是否已关闭
};
}  // namespace my_dock::wallpaperhost
