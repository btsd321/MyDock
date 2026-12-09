/**
 * @file   SceneRenderer.hpp
 * @brief  Wallpaper Engine 场景渲染器：把场景按指定尺寸与时间渲染成一帧 QImage，
 *         或直接渲染进共享纹理（不回读）。
 *
 * @details
 * 本类是壁纸辅助进程里「场景播放器」与渲染实现之间的唯一接口：
 * - `open()`：解析 scene.pkg / 松散目录（格式层 `my_dock_wallpaper_format`），组装图层、
 *   上传纹理、编译着色器，并按偏好创建渲染设备（`rhi::createPreferredRenderDevice()`）；
 * - `render()`：按目标尺寸与场景时间出一帧，输出与 `VideoDecoder` 相同的口径
 *   （`Format_ARGB32_Premultiplied`，等比铺满 + 居中裁切到目标尺寸）；
 * - `prepareExternalTargets()` / `renderToExternal()`：把 D3D11 共享纹理导入成渲染目标，
 *   直接渲染进去并等待 GPU 完成（启动台窗口呈现的直出路径，不经过 CPU 回读）；
 * - `isAnimated()`：渲染器实际输出的帧是否随时间变化；false 时调用方只需渲染一帧。
 * 渲染器不支持的对象类型（粒子、文字、光源、音频等）跳过，其余图层照常渲染。
 *
 * @note
 * - 只在创建它的线程上使用（辅助进程的渲染线程）；不是线程安全的。
 * - 实现用 PIMPL：Vulkan、glslang 等头文件不进本头。
 * - 失败不抛异常，统一写 `QString* error` 并返回 false / `nullopt`。
 */
#pragma once

#include <QImage>
#include <QList>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <optional>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/common/types/RenderBackend.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaper::scene
{
/**
 * @brief 场景渲染器。
 */
class SceneRenderer final
{
public:
    /// @brief 构造一个未打开任何场景的渲染器；不会创建渲染设备。
    SceneRenderer();

    /// @brief 析构：按「句柄先于设备」的顺序释放场景资源与渲染设备。
    ~SceneRenderer();

    /// @brief 移动构造：源对象变为未打开状态。
    SceneRenderer(SceneRenderer&& other) noexcept;

    /// @brief 移动赋值：先关闭并释放自己持有的场景。
    SceneRenderer& operator=(SceneRenderer&& other) noexcept;

    /// @brief 拷贝构造被禁止：内部持有独占的设备与资源句柄。
    SceneRenderer(const SceneRenderer&) = delete;

    /// @brief 拷贝赋值被禁止：内部持有独占的设备与资源句柄。
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    /**
     * @brief 打开一个场景并准备渲染资源。
     * @param source 场景来源（项目目录、scene.pkg 路径与 WE 内置 assets 目录）。
     * @param preference 渲染后端偏好。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；场景无法解析、没有可渲染图层或渲染设备不可用时返回 false。
     * @note 重复调用会先关闭上一个场景。
     */
    bool open(const SceneSource& source, RenderBackendPreference preference, QString* error);

    /// @brief 释放场景与渲染设备；未打开时为空操作。
    void close();

    /// @brief 是否已成功打开。
    bool isOpen() const;

    /**
     * @brief 实际使用的渲染后端。
     * @return 已打开时返回后端种类；未打开时返回 `nullopt`。
     */
    std::optional<RenderBackendKind> backend() const;

    /**
     * @brief 渲染器输出的帧是否随时间变化。
     * @return 有图层使用 GIF 动画纹理（按帧表时长循环），或至少一个成功规划并引用
     *         `g_Time` / `g_Frametime` 的 effect 时返回 true；否则返回 false。规划失败的
     *         effect 不参与判据。未打开时返回 false。
     */
    bool isAnimated() const;

    /**
     * @brief 场景的原生构图尺寸（正交投影宽高，缺失时取主图层尺寸）。
     * @return 像素尺寸；未打开时返回空尺寸。
     */
    QSize sceneSize() const;

    /**
     * @brief 渲染一帧。
     * @param targetSize 输出像素尺寸，必须非空且不超过 `kMaxBackdropFramePixels`。
     * @param timeMs 场景时间（毫秒，从 0 起），驱动 `g_Time` 等时间常量。
     * @param error 失败原因，可为 nullptr。
     * @return `Format_ARGB32_Premultiplied` 的帧（等比铺满后居中裁切到 targetSize）；
     *         未打开、尺寸无效或设备丢失时返回 `nullopt`。
     */
    std::optional<QImage> render(const QSize& targetSize, qint64 timeMs, QString* error);

    /**
     * @brief 为外部共享纹理准备输出目标（Vulkan 直接渲染进 D3D11 共享纹理，不回读）。
     * @param sharedHandles 每张纹理的 NT 句柄（调用方持有，渲染器不关闭）。
     * @param frameSize 帧像素尺寸。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；后端不支持外部目标、导入失败或尺寸非法时返回 false。
     * @note 必须在 `open()` 之后调用；成功后 `renderToExternal()` 可用，`render()` 不受影响。
     */
    bool prepareExternalTargets(const QList<void*>& sharedHandles, QSize frameSize, QString* error);

    /**
     * @brief 设置纹理解码上限（超过它的封装图像按比例缩小后解码）。
     * @param limit 像素尺寸；为空表示不限制。
     * @note 在 `open()` 前设置，`open()` 时按场景构图换算成实际上限（见 `coverTextureLimit()`）
     *       并固定下来；之后改变输出帧尺寸不会重新解码纹理，调用方应按最大输出尺寸设限。
     * @note 内部目标与共享纹理目标共用同一份上限；带帧表的动画纹理不受限制（整尺寸解码）。
     */
    void setTextureSizeLimit(QSize limit);

    /// @brief 是否已准备好外部输出目标。
    bool hasExternalTargets() const;

    /**
     * @brief 渲染一帧到外部目标并等待 GPU 完成（不回读）。
     * @param index 外部目标下标（与 `prepareExternalTargets()` 的句柄顺序一致）。
     * @param timeMs 场景时间（毫秒）。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；未准备外部目标、下标越界或渲染失败返回 false。
     * @note 返回 true 表示这一帧已经写完，调用方可以通知消费端读取该张共享纹理。
     */
    bool renderToExternal(qint32 index, qint64 timeMs, QString* error);

private:
    /**
     * @brief 渲染一帧到指定目标。
     * @param output 输出目标（内部目标或外部导入目标）。
     * @param outputSize 输出像素尺寸。
     * @param outputFormat 输出目标的像素格式（决定主 pass 管线）。
     * @param timeMs 场景时间（毫秒）。
     * @param out 非空时回读成图像；为空时只提交并等待 GPU 完成（直出路径）。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool renderFrame(rhi::TargetHandle output, QSize outputSize, rhi::PixelFormat outputFormat,
                     qint64 timeMs, QImage* out, QString* error);

    struct Impl;
    std::unique_ptr<Impl> m_impl;  ///< 场景模型、渲染设备与资源
    QSize m_textureLimit;          ///< 纹理解码上限（open 时传给 Impl）
};
}  // namespace my_dock::wallpaper::scene
