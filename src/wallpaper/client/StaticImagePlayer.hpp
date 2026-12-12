/**
 * @file   StaticImagePlayer.hpp
 * @brief  静态图片背景播放器：在 dock 进程内的工作线程里把图片解码成一帧。
 *
 * @details
 * - `start()` / `updateSpec()` 用 `QtConcurrent::run` 在线程池里解码，GUI 线程不阻塞；
 * - 帧尺寸取 `backdropFrameSize(spec)`：模糊靠「按降采样尺寸出帧、绘制时平滑放大」实现，
 *   与 `win::renderWallpaper()` 的降采样倍数一致；
 * - 解码按「等比铺满 + 居中裁切」到帧尺寸，EXIF 方向自动转正；原图比帧小时整图解码，
 *   缩放解码只用于降采样（不放大）；
 * - 只出一帧，`isAnimated()` 恒为 false；`pause()` / `resume()` 为空操作。
 *
 * @note 解码函数 `renderStaticFrame()` 只用 `QImage` / `QImageReader`，可以在任意线程调用。
 *       全部成员函数只在 GUI 线程调用。
 */
#pragma once

#include <QFuture>
#include <QImage>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <optional>

#include "wallpaper/common/types/BackdropPlayer.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaper
{
/**
 * @brief 把图片解码成指定尺寸的一帧（线程安全）。
 * @param path 图片路径。
 * @param frameSize 输出像素尺寸，必须非空且不超过 `kMaxBackdropFramePixels`。
 * @return `Format_ARGB32_Premultiplied`、尺寸恰为 frameSize 的帧；文件不可读或尺寸无效返回空图。
 */
QImage renderStaticFrame(const QString& path, const QSize& frameSize);

/**
 * @brief 静态图片播放器。
 */
class StaticImagePlayer final : public BackdropPlayer
{
public:
    /**
     * @brief 构造播放器（不解码）。
     * @param path 图片路径。
     */
    explicit StaticImagePlayer(QString path);

    /// @brief 析构：不等待在途解码（任务不引用本对象，结果随 future 丢弃）。
    ~StaticImagePlayer() override;

    StaticImagePlayer(const StaticImagePlayer&) = delete;
    StaticImagePlayer& operator=(const StaticImagePlayer&) = delete;

    /**
     * @brief 开始解码。
     * @param spec 播放参数。
     * @param error 失败原因，可为 nullptr。
     * @return 路径为空或帧尺寸无效返回 false；否则返回 true 并在工作线程里解码
     *         （上一次解码失败时会重新排一次）。
     */
    bool start(const PlaybackSpec& spec, QString* error) override;

    /**
     * @brief 更新播放参数；帧尺寸变化时重新解码。
     * @param spec 播放参数。
     */
    void updateSpec(const PlaybackSpec& spec) override;

    /// @brief 空操作：静态图片不出新帧。
    void pause() override;

    /// @brief 空操作。
    void resume() override;

    /// @brief 恒为 false。
    bool isAnimated() const override;

    /**
     * @brief 解码是否失败。
     * @param error 失败原因，可为 nullptr。
     * @return 解码结束且结果为空图返回 true。
     */
    bool hasFailed(QString* error) const override;

    /**
     * @brief 取解码好的帧（每次解码只返回一次）。
     * @return 解码完成且尚未取走时返回帧，否则 `nullopt`。
     */
    std::optional<QImage> takeFrame() override;

    /**
     * @brief 忽略帧就绪回调：静态图片只出一次帧，没有「持续发布」可通知。
     * @param callback 回调（丢弃）。
     */
    void setFrameReadyCallback(FrameReadyCallback callback) override;

    /// @brief 静态图不走共享纹理：空实现。
    void setTextureHandlesCallback(TextureHandlesCallback callback) override;

    /// @brief 静态图不走共享纹理：空实现。
    void setFrameTextureCallback(FrameTextureCallback callback) override;

private:
    /**
     * @brief 按帧尺寸排一次解码。
     * @param frameSize 帧尺寸。
     */
    void schedule(const QSize& frameSize);

    QString m_path;            ///< 图片路径
    QSize m_frameSize;         ///< 当前请求的帧尺寸
    QFuture<QImage> m_future;  ///< 在途或已完成的解码
    bool m_pending{false};     ///< 有一次解码结果尚未被 takeFrame() 取走
    bool m_failed{false};      ///< 最近一次解码失败
};
}  // namespace my_dock::wallpaper
