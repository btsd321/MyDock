/**
 * @file   VkHandles.hpp
 * @brief  Vulkan 对象的 RAII 包装：设备级对象（`vkDestroyXxx`）与 VMA 分配的图像 / 缓冲。
 *
 * @details
 * - `DeviceObject<T>`：持有 `VkDevice` + 销毁函数指针 + 句柄，析构时调用
 *   `destroy(device, handle, nullptr)`；销毁函数来自每个设备自己的 `VolkDeviceTable`，
 *   同一进程里的多个设备互不干扰；
 * - `AllocatedImage` / `AllocatedBuffer`：析构时调用 `vmaDestroyImage` / `vmaDestroyBuffer`。
 * 全部只能移动不能拷贝。
 *
 * @note 内部头：只允许 `scene/vulkan/` 下的 .cpp 包含。包装对象必须先于所属设备与分配器析构。
 */
#pragma once

#include <utility>

#include "wallpaper/common/render/vulkan/VkCommon.hpp"

namespace my_dock::wallpaper::vulkan
{
/**
 * @brief 设备级 Vulkan 对象的独占包装。
 * @tparam T 非可分派句柄类型（VkImageView、VkPipeline 等）。
 */
template <typename T>
class DeviceObject final
{
public:
    /// 销毁函数签名，与 `PFN_vkDestroyXxx` 一致。
    using DestroyFn = void(VKAPI_PTR*)(VkDevice, T, const VkAllocationCallbacks*);

    /// @brief 构造一个空包装（不持有任何对象）。
    DeviceObject() = default;

    /**
     * @brief 接管一个句柄。
     * @param device 所属设备。
     * @param destroy 销毁函数。
     * @param handle 句柄；可以为 VK_NULL_HANDLE。
     */
    DeviceObject(VkDevice device, DestroyFn destroy, T handle) noexcept
        : m_device(device), m_destroy(destroy), m_handle(handle)
    {
    }

    /// @brief 析构：销毁持有的对象。
    ~DeviceObject()
    {
        reset();
    }

    /// @brief 拷贝构造被禁止：对象所有权唯一。
    DeviceObject(const DeviceObject&) = delete;

    /// @brief 拷贝赋值被禁止：对象所有权唯一。
    DeviceObject& operator=(const DeviceObject&) = delete;

    /// @brief 移动构造：源对象变为空。
    DeviceObject(DeviceObject&& other) noexcept
        : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
          m_destroy(std::exchange(other.m_destroy, nullptr)),
          m_handle(std::exchange(other.m_handle, VK_NULL_HANDLE))
    {
    }

    /// @brief 移动赋值：先销毁自己持有的对象。
    DeviceObject& operator=(DeviceObject&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
            m_destroy = std::exchange(other.m_destroy, nullptr);
            m_handle = std::exchange(other.m_handle, VK_NULL_HANDLE);
        }
        return *this;
    }

    /// @brief 取原始句柄（所有权不变）。
    T get() const
    {
        return m_handle;
    }

    /// @brief 销毁持有的对象并置空。
    void reset()
    {
        if (m_handle != VK_NULL_HANDLE && m_destroy != nullptr)
        {
            m_destroy(m_device, m_handle, nullptr);
        }
        m_handle = VK_NULL_HANDLE;
    }

private:
    VkDevice m_device{VK_NULL_HANDLE};  ///< 所属设备（不拥有）
    DestroyFn m_destroy{nullptr};       ///< 销毁函数
    T m_handle{VK_NULL_HANDLE};         ///< 被接管的句柄
};

/**
 * @brief VMA 分配的图像。
 */
class AllocatedImage final
{
public:
    /// @brief 构造一个空包装（不持有任何图像）。
    AllocatedImage() = default;

    /**
     * @brief 接管图像与其内存。
     * @param allocator 分配器。
     * @param image 图像。
     * @param allocation 内存分配。
     */
    AllocatedImage(VmaAllocator allocator, VkImage image, VmaAllocation allocation) noexcept
        : m_allocator(allocator), m_image(image), m_allocation(allocation)
    {
    }

    /// @brief 析构：释放图像与内存。
    ~AllocatedImage()
    {
        reset();
    }

    /// @brief 拷贝构造被禁止：图像所有权唯一。
    AllocatedImage(const AllocatedImage&) = delete;

    /// @brief 拷贝赋值被禁止：图像所有权唯一。
    AllocatedImage& operator=(const AllocatedImage&) = delete;

    /// @brief 移动构造：源对象变为空。
    AllocatedImage(AllocatedImage&& other) noexcept
        : m_allocator(std::exchange(other.m_allocator, VK_NULL_HANDLE)),
          m_image(std::exchange(other.m_image, VK_NULL_HANDLE)),
          m_allocation(std::exchange(other.m_allocation, VK_NULL_HANDLE))
    {
    }

    /// @brief 移动赋值：先释放自己持有的图像。
    AllocatedImage& operator=(AllocatedImage&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            m_allocator = std::exchange(other.m_allocator, VK_NULL_HANDLE);
            m_image = std::exchange(other.m_image, VK_NULL_HANDLE);
            m_allocation = std::exchange(other.m_allocation, VK_NULL_HANDLE);
        }
        return *this;
    }

    /// @brief 图像句柄。
    VkImage image() const
    {
        return m_image;
    }

    /// @brief 释放图像与内存并置空。
    void reset()
    {
        if (m_image != VK_NULL_HANDLE)
        {
            vmaDestroyImage(m_allocator, m_image, m_allocation);
        }
        m_image = VK_NULL_HANDLE;
        m_allocation = VK_NULL_HANDLE;
    }

private:
    VmaAllocator m_allocator{VK_NULL_HANDLE};    ///< 分配器（不拥有）
    VkImage m_image{VK_NULL_HANDLE};             ///< 图像
    VmaAllocation m_allocation{VK_NULL_HANDLE};  ///< 内存
};

/**
 * @brief VMA 分配的缓冲（可带持久映射指针）。
 */
class AllocatedBuffer final
{
public:
    /// @brief 构造一个空包装（不持有任何缓冲）。
    AllocatedBuffer() = default;

    /**
     * @brief 接管缓冲与其内存。
     * @param allocator 分配器。
     * @param buffer 缓冲。
     * @param allocation 内存分配。
     * @param mapped 持久映射地址；未映射为 nullptr。
     * @param size 缓冲字节数。
     */
    AllocatedBuffer(VmaAllocator allocator, VkBuffer buffer, VmaAllocation allocation, void* mapped,
                    VkDeviceSize size) noexcept
        : m_allocator(allocator),
          m_buffer(buffer),
          m_allocation(allocation),
          m_mapped(mapped),
          m_size(size)
    {
    }

    /// @brief 析构：释放缓冲与内存。
    ~AllocatedBuffer()
    {
        reset();
    }

    /// @brief 拷贝构造被禁止：缓冲所有权唯一。
    AllocatedBuffer(const AllocatedBuffer&) = delete;

    /// @brief 拷贝赋值被禁止：缓冲所有权唯一。
    AllocatedBuffer& operator=(const AllocatedBuffer&) = delete;

    /// @brief 移动构造：源对象变为空。
    AllocatedBuffer(AllocatedBuffer&& other) noexcept
        : m_allocator(std::exchange(other.m_allocator, VK_NULL_HANDLE)),
          m_buffer(std::exchange(other.m_buffer, VK_NULL_HANDLE)),
          m_allocation(std::exchange(other.m_allocation, VK_NULL_HANDLE)),
          m_mapped(std::exchange(other.m_mapped, nullptr)),
          m_size(std::exchange(other.m_size, 0))
    {
    }

    /// @brief 移动赋值：先释放自己持有的缓冲。
    AllocatedBuffer& operator=(AllocatedBuffer&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            m_allocator = std::exchange(other.m_allocator, VK_NULL_HANDLE);
            m_buffer = std::exchange(other.m_buffer, VK_NULL_HANDLE);
            m_allocation = std::exchange(other.m_allocation, VK_NULL_HANDLE);
            m_mapped = std::exchange(other.m_mapped, nullptr);
            m_size = std::exchange(other.m_size, 0);
        }
        return *this;
    }

    /// @brief 缓冲句柄。
    VkBuffer buffer() const
    {
        return m_buffer;
    }

    /// @brief 内存分配（flush / invalidate 用）。
    VmaAllocation allocation() const
    {
        return m_allocation;
    }

    /// @brief 持久映射地址；未映射为 nullptr。
    void* mapped() const
    {
        return m_mapped;
    }

    /// @brief 缓冲字节数。
    VkDeviceSize size() const
    {
        return m_size;
    }

    /// @brief 释放缓冲与内存并置空。
    void reset()
    {
        if (m_buffer != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(m_allocator, m_buffer, m_allocation);
        }
        m_buffer = VK_NULL_HANDLE;
        m_allocation = VK_NULL_HANDLE;
        m_mapped = nullptr;
        m_size = 0;
    }

private:
    VmaAllocator m_allocator{VK_NULL_HANDLE};    ///< 分配器（不拥有）
    VkBuffer m_buffer{VK_NULL_HANDLE};           ///< 缓冲
    VmaAllocation m_allocation{VK_NULL_HANDLE};  ///< 内存
    void* m_mapped{nullptr};                     ///< 持久映射地址
    VkDeviceSize m_size{0};                      ///< 字节数
};
}  // namespace my_dock::wallpaper::vulkan
