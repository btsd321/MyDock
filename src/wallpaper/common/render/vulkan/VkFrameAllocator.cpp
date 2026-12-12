/**
 * @file   VkFrameAllocator.cpp
 * @brief  帧内 uniform 与描述符分配的实现。
 */
#include <array>
#include <cstring>
#include <optional>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/common/render/vulkan/VkCommon.hpp"
#include "wallpaper/common/render/vulkan/VkFrameAllocator.hpp"
#include "wallpaper/common/render/vulkan/detail/VkDeviceSupport.hpp"

namespace my_dock::wallpaper::vulkan
{
using namespace detail;

/**
 * @brief 构造。
 * @param context Vulkan 上下文（非拥有）。
 */
VkFrameAllocator::VkFrameAllocator(VkContext& context) : m_context(context)
{
}

bool VkFrameAllocator::allocateUniform(const QByteArray& bytes, VkBuffer* buffer,
                                       VkDeviceSize* offset, QString* error)
{
    const VkDeviceSize size = static_cast<VkDeviceSize>(bytes.size());
    const VkDeviceSize align =
        qMax<VkDeviceSize>(1, m_context.limits().minUniformBufferOffsetAlignment);
    UniformChunk* chosen = nullptr;
    VkDeviceSize start = 0;
    for (UniformChunk& chunk : m_uniformChunks)
    {
        const VkDeviceSize candidate = alignUp(chunk.used, align);
        if (candidate + size <= chunk.buffer.size())
        {
            chosen = &chunk;
            start = candidate;
            break;
        }
    }
    if (chosen == nullptr)
    {
        std::optional<AllocatedBuffer> created =
            createHostBuffer(m_context, qMax(kUniformChunkBytes, size),
                             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, false, error);
        if (!created.has_value())
        {
            return false;
        }
        m_uniformChunks.push_back(UniformChunk{std::move(*created), 0});
        chosen = &m_uniformChunks.back();
        start = 0;
    }
    std::memcpy(static_cast<char*>(chosen->buffer.mapped()) + start, bytes.constData(),
                static_cast<size_t>(size));
    // 内存可能不是主机一致的：写完立即 flush
    vmaFlushAllocation(m_context.allocator(), chosen->buffer.allocation(), start, size);
    chosen->used = start + size;
    *buffer = chosen->buffer.buffer();
    *offset = start;
    return true;
}

VkDescriptorSet VkFrameAllocator::allocateDescriptorSet(VkDescriptorSetLayout layout,
                                                        QString* error)
{
    for (;;)
    {
        if (m_currentPool >= static_cast<qsizetype>(m_descriptorPools.size()) &&
            !addDescriptorPool(error))
        {
            return VK_NULL_HANDLE;
        }
        VkDescriptorSetAllocateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        info.descriptorPool = m_descriptorPools.at(static_cast<size_t>(m_currentPool)).get();
        info.descriptorSetCount = 1;
        info.pSetLayouts = &layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        const VkResult result =
            m_context.vk().vkAllocateDescriptorSets(m_context.device(), &info, &set);
        if (result == VK_SUCCESS)
        {
            return set;
        }
        if (result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL)
        {
            checkResult(result, "vkAllocateDescriptorSets", error);
            return VK_NULL_HANDLE;
        }
        // 当前池用尽：换下一个池（必要时新建）
        ++m_currentPool;
    }
}

void VkFrameAllocator::reset()
{
    for (UniformChunk& chunk : m_uniformChunks)
    {
        chunk.used = 0;
    }
    for (const DeviceObject<VkDescriptorPool>& pool : m_descriptorPools)
    {
        m_context.vk().vkResetDescriptorPool(m_context.device(), pool.get(), 0);
    }
    m_currentPool = 0;
}

bool VkFrameAllocator::addDescriptorPool(QString* error)
{
    const std::array<VkDescriptorPoolSize, 2> sizes{
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsPerPool},
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                             kSetsPerPool * static_cast<quint32>(rhi::kMaxTextureSlots)}};
    VkDescriptorPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info.maxSets = kSetsPerPool;
    info.poolSizeCount = static_cast<quint32>(sizes.size());
    info.pPoolSizes = sizes.data();
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (!checkResult(
            m_context.vk().vkCreateDescriptorPool(m_context.device(), &info, nullptr, &pool),
            "vkCreateDescriptorPool", error))
    {
        return false;
    }
    m_descriptorPools.emplace_back(m_context.device(), m_context.vk().vkDestroyDescriptorPool,
                                   pool);
    return true;
}
}  // namespace my_dock::wallpaper::vulkan
