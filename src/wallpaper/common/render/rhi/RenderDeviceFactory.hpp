/**
 * @file   RenderDeviceFactory.hpp
 * @brief  按后端种类或用户偏好创建渲染设备。
 *
 * @details
 * - `createRenderDevice(kind)`：只创建指定后端，失败返回空指针；
 * - `createPreferredRenderDevice(preference)`：`Auto` 依次尝试 Vulkan、OpenGL，返回第一个成功的；
 *   `Vulkan` / `OpenGL` 只尝试对应后端、不回退。每一次失败的原因都追加到 error 里（换行分隔），
 *   日志能看出每个后端为什么没用上。
 *
 * @note OpenGL 后端没有实现：`createRenderDevice(OpenGL)` 恒返回空并写「未实现」。
 */
#pragma once

#include <QString>
#include <memory>

#include "wallpaper/common/render/rhi/RenderDevice.hpp"
#include "wallpaper/common/types/RenderBackend.hpp"

namespace my_dock::wallpaper::rhi
{
/// 渲染设备的独占指针。
using RenderDevicePtr = std::unique_ptr<RenderDevice>;

/**
 * @brief 创建指定后端的设备。
 * @param kind 后端种类。
 * @param error 失败原因，可为 nullptr。
 * @return 设备；后端不可用（无驱动、无合适适配器、未实现）返回空指针。
 */
RenderDevicePtr createRenderDevice(RenderBackendKind kind, QString* error);

/**
 * @brief 按偏好创建设备（`Auto` 时带回退）。
 * @param preference 用户偏好。
 * @param error 所有尝试的失败原因，可为 nullptr。
 * @return 第一个创建成功的设备；全部失败返回空指针。
 */
RenderDevicePtr createPreferredRenderDevice(RenderBackendPreference preference, QString* error);
}  // namespace my_dock::wallpaper::rhi
