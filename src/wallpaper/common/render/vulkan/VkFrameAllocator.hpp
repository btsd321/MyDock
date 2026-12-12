/**
 * @file   VkFrameAllocator.hpp
 * @brief  一帧内用完即弃的 GPU 内存与描述符分配：uniform 分块缓冲与描述符池。
 *
 * @details
 * 每次绘制都要一段 uniform 数据和一个描述符集。逐次分配 Vulkan 对象太贵，做法是按帧攒：
 * uniform 写进若干块主机可见的持久映射缓冲（写完立刻 flush），描述符集从按需新建的池里切，
 * 帧提交或放弃时调用 `reset()` 把两者归零——缓冲不释放、池只 reset，下一帧继续复用。
 *
 * 与 `VkRenderDevice` 的关系：设备持有本对象并转发三个入口，帧生命周期结束时调用 `reset()`。
 * 采样器是跨帧持久的缓存，不在本类里。
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <cstdint>
#include <vector>

#include "wallpaper/common/render/vulkan/VkContext.hpp"
#include "wallpaper/common/render/vulkan/VkHandles.hpp"
#include "wallpaper/common/render/vulkan/VkResources.hpp"

namespace my_dock::wallpaper::vulkan
{
/**
 * @brief 一帧内按需分配的 uniform 缓冲与描述符池。
 */
class VkFrameAllocator
{
public:
    /**
     * @brief 构造。
     * @param context Vulkan 上下文（非拥有）。
     */
    explicit VkFrameAllocator(VkContext& context);

    /**
     * @brief 在本帧的 uniform 缓冲里分配一段空间并写入数据。
     * @param bytes 数据。
     * @param buffer 输出缓冲。
     * @param offset 输出偏移。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool allocateUniform(const QByteArray& bytes, VkBuffer* buffer, VkDeviceSize* offset,
                         QString* error);

    /**
     * @brief 从本帧的描述符池分配一个描述符集。
     * @param layout 描述符集布局。
     * @param error 失败原因，可为 nullptr。
     * @return 描述符集；失败返回 VK_NULL_HANDLE。
     */
    VkDescriptorSet allocateDescriptorSet(VkDescriptorSetLayout layout, QString* error);

    /**
     * @brief 把 uniform 用量与描述符池归零，供下一帧复用。
     * @note 只重置不释放：缓冲块与池本身会留到设备销毁。
     */
    void reset();

private:
    /**
     * @brief 一块 uniform 数据缓冲及其已用字节数。
     */
    struct UniformChunk
    {
        AllocatedBuffer buffer;  ///< 主机可见、持久映射的 uniform 缓冲
        VkDeviceSize used{0};    ///< 本帧已用字节数
    };

    /**
     * @brief 创建一个描述符池并加入池列表。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool addDescriptorPool(QString* error);

    VkContext& m_context;                                           ///< Vulkan 上下文（非拥有）
    std::vector<UniformChunk> m_uniformChunks;                      ///< uniform 分块缓冲
    std::vector<DeviceObject<VkDescriptorPool>> m_descriptorPools;  ///< 描述符池
    qsizetype m_currentPool{0};                                     ///< 本帧正在使用的池下标
};
}  // namespace my_dock::wallpaper::vulkan
