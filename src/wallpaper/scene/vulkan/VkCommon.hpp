/**
 * @file   VkCommon.hpp
 * @brief  Vulkan 后端内部公共头：volk 与 VMA 的包含顺序、结果码转文本与失败判定。
 *
 * @details
 * - volk 在运行时加载 vulkan-1.dll，要求在任何 Vulkan 头之前定义 `VK_NO_PROTOTYPES`；
 *   `volk.h` 自己会定义它，因此本头先包含 `volk.h`；
 * - VMA 的 Vulkan 函数指针全部由 volk 提供（`vmaImportVulkanFunctionsFromVolk()`），
 *   该函数只有在 `volk.h` 先于 `vk_mem_alloc.h` 包含时才会声明。
 *
 * @note 内部头：只允许 `scene/vulkan/` 下的 .cpp 包含；Vulkan / VMA 类型不出现在本目录以外。
 */
#pragma once

#include <volk.h>

// VMA 不直接链接 vulkan-1.lib，也不自己查函数指针：两者都关掉，统一从 volk 导入
#ifndef VMA_STATIC_VULKAN_FUNCTIONS
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#endif
#ifndef VMA_DYNAMIC_VULKAN_FUNCTIONS
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0
#endif
#include <vk_mem_alloc.h>

#include <QString>

namespace my_dock::wallpaper::vulkan
{
/**
 * @brief 把 VkResult 转成可读文本（日志与错误信息用）。
 * @param result 结果码。
 * @return 枚举名，例如 `VK_ERROR_DEVICE_LOST`；未识别的值返回数值。
 */
QString resultText(VkResult result);

/**
 * @brief 判断调用是否成功，失败时写错误信息。
 * @param result 结果码。
 * @param what 失败的调用名（如 `vkCreateImage`）。
 * @param error 失败原因，可为 nullptr。
 * @return `VK_SUCCESS` 返回 true。
 */
bool checkResult(VkResult result, const char* what, QString* error);
}  // namespace my_dock::wallpaper::vulkan
