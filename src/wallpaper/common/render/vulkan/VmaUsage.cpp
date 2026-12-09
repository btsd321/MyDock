/**
 * @file   VmaUsage.cpp
 * @brief  Vulkan Memory Allocator 的实现单元：整个程序只在这里定义 `VMA_IMPLEMENTATION`。
 *
 * @note VMA 的实现在 Windows 上包含 `<windows.h>`，先定义 `NOMINMAX` 与
 *       `WIN32_LEAN_AND_MEAN`，避免 min/max 宏污染与多余的 Win32 头。
 *       VMA 的 Vulkan 函数指针配置只在 `VkCommon.hpp` 里定义（`VMA_IMPLEMENTATION` 必须先于
 *       该头里的 `vk_mem_alloc.h`），实现与调用方因此不会再出现两份各自生效的宏取值。
 */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <volk.h>

#define VMA_IMPLEMENTATION
#include "wallpaper/common/render/vulkan/VkCommon.hpp"
