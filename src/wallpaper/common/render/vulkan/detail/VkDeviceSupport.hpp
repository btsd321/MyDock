/**
 * @file   VkDeviceSupport.hpp
 * @brief  Vulkan 设备实现的内部常量与工具（渲染通道与资源两处实现文件共用）。
 *
 * @details
 * 渲染通道与资源两条实现路径共用的工具：缓冲对齐、采样器缓存键、错误写入，以及 uniform
 * 分块与描述符池的容量常量。日志类别在此声明，定义在 `VkRenderDevice.cpp`。
 */
#pragma once

#include <QLoggingCategory>
#include <QString>
#include <QtGlobal>

#include "wallpaper/common/render/vulkan/VkHandles.hpp"

namespace my_dock::wallpaper::vulkan
{
Q_DECLARE_LOGGING_CATEGORY(lcVkDevice)
}  // namespace my_dock::wallpaper::vulkan

namespace my_dock::wallpaper::vulkan::detail
{
/// 单块 uniform 缓冲的默认字节数。
inline constexpr VkDeviceSize kUniformChunkBytes = 256 * 1024;

/// 单个描述符池可分配的描述符集数。
inline constexpr quint32 kSetsPerPool = 256;

/**
 * @brief 把值向上对齐。
 * @param value 值。
 * @param align 对齐（正数）。
 * @return 对齐后的值。
 */
inline VkDeviceSize alignUp(VkDeviceSize value, VkDeviceSize align)
{
    return ((value + align - 1) / align) * align;
}

/**
 * @brief 采样器缓存键。
 * @param address 寻址方式。
 * @param linear 是否线性过滤。
 * @return 键。
 */
inline qint32 samplerKey(rhi::AddressMode address, bool linear)
{
    return static_cast<qint32>(address) * 2 + (linear ? 1 : 0);
}

/**
 * @brief 写入失败原因。
 * @param error 输出位置，可为 nullptr。
 * @param message 原因。
 */
inline void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}
}  // namespace my_dock::wallpaper::vulkan::detail

namespace my_dock::wallpaper::vulkan
{
using detail::alignUp;
using detail::kSetsPerPool;
using detail::kUniformChunkBytes;
using detail::samplerKey;
using detail::setError;
}  // namespace my_dock::wallpaper::vulkan
