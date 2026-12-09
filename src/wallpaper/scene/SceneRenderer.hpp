/**
 * @file   SceneRenderer.hpp
 * @brief  Wallpaper Engine 场景渲染器：把一个场景按指定尺寸与时间渲染成一帧 QImage。
 *
 * @details
 * 本类是壁纸辅助进程里「场景播放器」与渲染实现之间的唯一接口：
 * - `open()`：解析 scene.pkg / 松散目录（格式层 `my_dock_wallpaper_format`），组装图层、
 *   上传纹理、编译着色器，并按偏好创建渲染设备（`rhi::createPreferredRenderDevice()`）；
 * - `render()`：按目标尺寸与场景时间出一帧，输出与 `VideoDecoder` 相同的口径
 *   （`Format_ARGB32_Premultiplied`，等比铺满 + 居中裁切到目标尺寸）；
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
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <optional>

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

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;  ///< 场景模型、渲染设备与资源
};
}  // namespace my_dock::wallpaper::scene
