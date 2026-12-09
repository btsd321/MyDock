/**
 * @file   VkContext.hpp
 * @brief  无 surface 的离屏 Vulkan 上下文：实例、物理设备选择、逻辑设备、图形队列、VMA
 * 分配器与命令池。
 *
 * @details
 * - volk 在运行时加载 vulkan-1.dll；没有加载器或驱动时 `create()` 返回空并写明原因，不崩溃；
 * - 要求实例与物理设备都支持 Vulkan 1.1；多张卡时独显优先（独显 > 核显 > 虚拟 > CPU）；
 * - 设备函数走每个上下文自己的 `VolkDeviceTable`，同一进程里多个上下文互不覆盖；
 * - 只使用一个图形队列；`submitAndWait()` 同步提交，超时或设备丢失后上下文进入「丢失」状态。
 *
 * @note
 * - 内部头：只允许 `scene/vulkan/` 下的 .cpp 包含。
 * - 只在创建它的线程上使用。实例级函数指针是 volk 的全局量，创建与销毁过程用进程级互斥锁串行化。
 */
#pragma once

#include <QHash>
#include <QString>
#include <QtGlobal>
#include <memory>

#include "wallpaper/common/render/vulkan/VkCommon.hpp"

namespace my_dock::wallpaper::vulkan
{
/**
 * @brief 离屏 Vulkan 上下文。
 */
class VkContext final
{
public:
    /**
     * @brief 创建上下文。
     * @param error 失败原因，可为 nullptr。
     * @return 上下文；没有 Vulkan 运行时、版本低于 1.1、没有带图形队列的适配器或创建失败时返回空。
     */
    static std::unique_ptr<VkContext> create(QString* error);

    /**
     * @brief 析构：等待设备空闲（已判定丢失时跳过，避免队列上的提交一直不完成把关闭卡死），
     *        然后依次释放栅栏、命令池、VMA 分配器、逻辑设备与实例。
     * @note 包装图像 / 缓冲 / 管线的对象必须先于本上下文析构。
     */
    ~VkContext();

    /// @brief 拷贝构造被禁止：持有独占的 Vulkan 对象。
    VkContext(const VkContext&) = delete;

    /// @brief 拷贝赋值被禁止：持有独占的 Vulkan 对象。
    VkContext& operator=(const VkContext&) = delete;

    /// @brief 设备级函数表。
    const VolkDeviceTable& vk() const
    {
        return m_vk;
    }

    /// @brief 逻辑设备。
    VkDevice device() const
    {
        return m_device;
    }

    /// @brief 物理设备（内存类型查询等需要）。
    VkPhysicalDevice physicalDevice() const
    {
        return m_physical;
    }

    /// @brief 图形队列。
    VkQueue queue() const
    {
        return m_queue;
    }

    /// @brief VMA 分配器。
    VmaAllocator allocator() const
    {
        return m_allocator;
    }

    /// @brief 命令池（允许单独重置命令缓冲）。
    VkCommandPool commandPool() const
    {
        return m_commandPool;
    }

    /// @brief 物理设备限制。
    const VkPhysicalDeviceLimits& limits() const
    {
        return m_limits;
    }

    /// @brief 后端与适配器描述（如 `vulkan 1.3 / NVIDIA GeForce RTX 4090`）。
    QString description() const
    {
        return m_description;
    }

    /// @brief 是否启用了 BC 块压缩纹理特性。
    bool blockCompressionEnabled() const
    {
        return m_bcEnabled;
    }

    /// @brief 是否启用了 Win32 外部内存扩展（可导入 D3D11 共享纹理）。
    bool externalMemoryEnabled() const
    {
        return m_externalMemory;
    }

    /// @brief 本设备对应的 LUID（用于和 D3D11 适配器匹配；同一 GPU 才能共享纹理）。
    quint64 luid() const
    {
        return m_luid;
    }

    /**
     * @brief 查询某格式在最优排布下的特性。
     * @param format 格式。
     * @return 特性位；创建时未查询过的格式返回 0。
     */
    VkFormatFeatureFlags formatFeatures(VkFormat format) const;

    /**
     * @brief 分配一个主命令缓冲并开始录制（一次性提交）。
     * @param error 失败原因，可为 nullptr。
     * @return 命令缓冲；失败返回 VK_NULL_HANDLE。
     */
    VkCommandBuffer beginOneShot(QString* error);

    /**
     * @brief 结束录制、提交并等待完成，然后释放命令缓冲。
     * @param cmd `beginOneShot()` 得到的命令缓冲。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool endOneShot(VkCommandBuffer cmd, QString* error);

    /**
     * @brief 提交一个已结束录制的命令缓冲并等待完成。
     * @param cmd 命令缓冲。
     * @param error 失败原因（含设备丢失、超时），可为 nullptr。
     * @return 成功返回 true；失败后 `isLost()` 为 true。
     */
    bool submitAndWait(VkCommandBuffer cmd, QString* error);

    /// @brief 设备是否已丢失（提交失败或等待超时）。
    bool isLost() const
    {
        return m_lost;
    }

private:
    /// @brief 构造一个空上下文；只用 `create()` 创建，失败时由 `unique_ptr` 立即释放。
    VkContext() = default;

    /**
     * @brief 创建实例。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool createInstance(QString* error);

    /**
     * @brief 选择物理设备与图形队列族。
     * @param error 失败原因，可为 nullptr。
     * @return 找到合适设备返回 true。
     */
    bool pickPhysicalDevice(QString* error);

    /**
     * @brief 创建逻辑设备、取队列并加载设备函数表。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool createDevice(QString* error);

    /**
     * @brief 创建 VMA 分配器、命令池与栅栏。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool createAllocatorAndPool(QString* error);

    /// @brief 查询并缓存本后端会用到的格式的特性。
    void cacheFormatFeatures();

    VkInstance m_instance{VK_NULL_HANDLE};                 ///< 实例
    PFN_vkDestroyInstance m_destroyInstance{nullptr};      ///< 本实例的销毁函数
    VkPhysicalDevice m_physical{VK_NULL_HANDLE};           ///< 选中的物理设备
    quint32 m_queueFamily{0};                              ///< 图形队列族
    VkDevice m_device{VK_NULL_HANDLE};                     ///< 逻辑设备
    VolkDeviceTable m_vk{};                                ///< 设备函数表
    VkQueue m_queue{VK_NULL_HANDLE};                       ///< 图形队列
    VmaAllocator m_allocator{VK_NULL_HANDLE};              ///< 分配器
    VkCommandPool m_commandPool{VK_NULL_HANDLE};           ///< 命令池
    VkFence m_fence{VK_NULL_HANDLE};                       ///< 同步提交用栅栏
    VkPhysicalDeviceLimits m_limits{};                     ///< 设备限制
    QString m_description;                                 ///< 描述
    bool m_bcEnabled{false};                               ///< 是否启用 BC 纹理
    bool m_externalMemory{false};                          ///< 是否启用 Win32 外部内存扩展
    quint64 m_luid{0};                                     ///< 物理设备 LUID
    bool m_lost{false};                                    ///< 是否已丢失
    QHash<qint32, VkFormatFeatureFlags> m_formatFeatures;  ///< 格式 → 最优排布特性
};
}  // namespace my_dock::wallpaper::vulkan
