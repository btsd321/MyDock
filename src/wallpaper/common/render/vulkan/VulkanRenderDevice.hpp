/**
 * @file   VulkanRenderDevice.hpp
 * @brief  Vulkan 后端的创建入口：建立无 surface 的离屏设备并以 `rhi::RenderDevice` 交出。
 *
 * @details 工厂（`rhi/RenderDeviceFactory.cpp`）经本函数取 Vulkan 设备；设备类型本身定义在
 *          `VkRenderDevice.hpp`（内部头），本头不包含任何 Vulkan / volk / VMA 头文件。
 *
 * @note 没有 Vulkan 运行时或合适的适配器时返回空并写明原因，不崩溃。
 */
#pragma once

#include <QString>
#include <memory>

#include "wallpaper/common/render/rhi/RenderDevice.hpp"

namespace my_dock::wallpaper::vulkan
{
/**
 * @brief 创建 Vulkan 渲染设备。
 * @param error 失败原因，可为 nullptr。
 * @return 设备；volk 加载失败、版本低于 1.1、没有带图形队列的适配器或初始化失败时返回空指针。
 */
std::unique_ptr<rhi::RenderDevice> createVulkanRenderDevice(QString* error);
}  // namespace my_dock::wallpaper::vulkan
