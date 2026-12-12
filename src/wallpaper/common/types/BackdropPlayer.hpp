/**
 * @file   BackdropPlayer.hpp
 * @brief  启动台背景播放器接口：静态图片、视频、场景三种实现对启动台统一成「取最新一帧」。
 *
 * @details
 * 启动台只认识本接口，不知道帧来自 dock 进程内解码（静态图片）还是壁纸辅助进程
 * （视频 / 场景，经共享内存）。约定的调用节奏：
 * 1. `start(spec)`：开始准备第一帧，立即返回，不阻塞 GUI；
 * 2. **帧就绪通知**：动态来源（视频 / 场景）有新帧时调用 `setFrameReadyCallback()` 注入的
 *    回调。回调只是一次「叫醒」：调用方应当把取帧 + 重绘排到下一轮事件循环再做，不要在
 *    回调栈里同步 `takeFrame()` —— 取帧可能判定播放器已失败并销毁它，那时正停在播放器
 *    自己的 `std::function` 里（`BackdropPresenter` 就是这么做的）；
 * 3. `takeFrame()`：取比上次更新的帧，没有则 `nullopt`（回调可能是多余的唤醒，
 *    与 mpv 的 render update callback 语义一致）；
 * 4. `isAnimated()` 在拿到第一帧后才可信：false 表示只会出这一帧；
 * 5. 启动台隐藏时 `pause()`，再次显示 `resume()`；参数变化（尺寸 / 像素比 / 模糊）
 *    调 `updateSpec()`；不用时直接析构。
 *
 * @note
 * - 所有成员函数只在 GUI 线程调用；实现内部的工作线程或远端进程对调用方不可见。
 * - 帧是已按 `backdropFrameSize(spec)` 尺寸出好的 `QImage::Format_ARGB32_Premultiplied`，
 *   已经过模糊降采样；调用方只负责按逻辑尺寸平滑放大贴图，不再自行裁切。
 * - 失败不抛异常：`start()` 返回 false 并写 error；运行期失败（辅助进程放弃重启等）由
 *   `hasFailed()` 反映，调用方据此回退到下一级来源。
 */
#pragma once

#include <QImage>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>
#include <optional>

#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaper
{
/**
 * @brief 背景播放器接口。
 */
class BackdropPlayer
{
public:
    /// @brief 帧就绪回调（在 GUI 线程调用）。
    using FrameReadyCallback = std::function<void()>;

    /// @brief 共享纹理句柄就绪回调：帧尺寸、已复制进本进程的句柄、环代号。
    using TextureHandlesCallback = std::function<void(QSize, QStringList, qint32)>;

    /// @brief 共享纹理帧就绪回调：环下标与环代号。
    using FrameTextureCallback = std::function<void(qint32, qint32)>;

    virtual ~BackdropPlayer() = default;

    /**
     * @brief 注册「有新帧」回调（可选；不注册时调用方只能自己轮询）。
     * @param callback 回调；为空表示取消。
     * @note 回调可能在没有新帧时也被调用（与其他唤醒合并），`takeFrame()` 会如实返回 nullopt。
     * @note 纯虚而不是给默认空实现：动态实现一旦漏写 override 就会静默退化成兜底轮询，
     *       纯虚能让这种遗漏在编译期暴露；没有持续出帧的播放器显式写一个空函数即可。
     */
    virtual void setFrameReadyCallback(FrameReadyCallback callback) = 0;

    /**
     * @brief 注册「共享纹理句柄就绪」回调（可选）。
     * @param callback 回调；为空表示取消。
     * @note 只在窗口呈现方式下触发；不支持共享纹理的实现写空函数即可。
     */
    virtual void setTextureHandlesCallback(TextureHandlesCallback callback) = 0;

    /**
     * @brief 注册「共享纹理里写好一帧」回调（可选）。
     * @param callback 回调；为空表示取消。
     * @note 只在窗口呈现方式下触发；不支持共享纹理的实现写空函数即可。
     */
    virtual void setFrameTextureCallback(FrameTextureCallback callback) = 0;

    /**
     * @brief 开始播放。
     * @param spec 输出帧参数。
     * @param error 失败时写入可读原因，可为 nullptr。
     * @return 已开始准备第一帧返回 true；参数无效（来源路径为空、帧尺寸为空或超上限）或
     *         来源无法定位（远端链路缺失或已放弃重试）返回 false。静态图片的文件读不到不在
     *         `start()` 里失败，由 `hasFailed()` 反映。
     * @note 立即返回，第一帧异步就绪；重复调用等价于 `updateSpec()`。
     */
    virtual bool start(const PlaybackSpec& spec, QString* error) = 0;

    /**
     * @brief 更新输出参数（尺寸、像素比、模糊、帧率、后端偏好）。
     * @param spec 新参数。
     * @note 新参数生效前 `takeFrame()` 仍可能返回旧尺寸的帧，调用方按帧自身尺寸贴图即可。
     */
    virtual void updateSpec(const PlaybackSpec& spec) = 0;

    /// @brief 暂停出帧（启动台隐藏）；静态播放器为空操作。
    virtual void pause() = 0;

    /// @brief 恢复出帧（启动台再次显示）。
    virtual void resume() = 0;

    /**
     * @brief 是否会持续出新帧。
     * @return true 表示动态（视频、带动画的场景）；false 表示只出一帧。
     * @note 第一帧就绪前返回值不可信，调用方应在 `takeFrame()` 首次返回帧之后再读。
     */
    virtual bool isAnimated() const = 0;

    /**
     * @brief 是否已经不可恢复地失败（调用方应回退到下一级来源）。
     * @param error 失败时写入原因，可为 nullptr。
     * @return 失败返回 true。
     */
    virtual bool hasFailed(QString* error) const = 0;

    /**
     * @brief 取比上一次调用更新的帧。
     * @return 有新帧返回帧图像；没有新帧返回 `nullopt`。
     * @note 只在 GUI 线程调用；返回的 QImage 与内部缓冲不共享内存，可以长期持有。
     */
    virtual std::optional<QImage> takeFrame() = 0;
};

/// 播放器的独占指针。
using BackdropPlayerPtr = std::unique_ptr<BackdropPlayer>;
}  // namespace my_dock::wallpaper
