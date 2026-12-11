/**
 * @file   VkRenderDeviceResources.cpp
 * @brief   Vulkan 设备的资源与描述符：采样器、uniform、描述符池、纹理解析与帧重置。
 *
 * @note 与 `VkRenderDevice.cpp` 同属 Vulkan 设备实现，按子职责分文件；设备状态仍由
 *       `VkRenderDevice` 持有，这里只放方法实现。
 */
#include <QLoggingCategory>
#include <array>
#include <cstring>
#include <iterator>
#include <utility>

// Win32 平台的 Vulkan 外部内存结构（VkImportMemoryWin32HandleInfoKHR 等）只在定义该宏时可见。
// 只在本 TU 定义：VMA 的头看到该宏会引用 volk 设备表里没有的 Win32 入口（VmaUsage.cpp
// 会编译失败）。
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif

#include "wallpaper/common/render/rhi/RenderValidation.hpp"
#include "wallpaper/common/render/vulkan/VkRenderDevice.hpp"
#include "wallpaper/common/render/vulkan/VulkanRenderDevice.hpp"

#include "wallpaper/common/render/vulkan/detail/VkDeviceSupport.hpp"

namespace my_dock::wallpaper::vulkan
{
VkSampler VkRenderDevice::samplerFor(rhi::AddressMode address, bool linear, QString* error)
{
    const qint32 key = samplerKey(address, linear);
    QSharedPointer<DeviceObject<VkSampler>> sampler = m_samplers.value(key);
    if (sampler.isNull())
    {
        DeviceObject<VkSampler> created = createSampler(*m_context, address, linear, error);
        if (created.get() == VK_NULL_HANDLE)
        {
            return VK_NULL_HANDLE;
        }
        sampler = QSharedPointer<DeviceObject<VkSampler>>::create(std::move(created));
        m_samplers.insert(key, sampler);
    }
    return sampler->get();
}

quint32 VkRenderDevice::nextId()
{
    ++m_lastId;
    if (m_lastId == 0)
    {
        m_lastId = 1;
    }
    return m_lastId;
}

bool VkRenderDevice::ensureRecording(QString* error)
{
    if (m_recording)
    {
        return true;
    }
    if (m_context->isLost())
    {
        setError(error, QStringLiteral("Vulkan 设备已丢失"));
        return false;
    }
    const VolkDeviceTable& vk = m_context->vk();
    if (!checkResult(vk.vkResetCommandBuffer(m_frameCmd, 0), "vkResetCommandBuffer", error))
    {
        return false;
    }
    VkCommandBufferBeginInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!checkResult(vk.vkBeginCommandBuffer(m_frameCmd, &info), "vkBeginCommandBuffer", error))
    {
        return false;
    }
    m_recording = true;
    return true;
}

bool VkRenderDevice::allocateUniform(const QByteArray& bytes, VkBuffer* buffer,
                                     VkDeviceSize* offset, QString* error)
{
    const VkDeviceSize size = static_cast<VkDeviceSize>(bytes.size());
    const VkDeviceSize align =
        qMax<VkDeviceSize>(1, m_context->limits().minUniformBufferOffsetAlignment);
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
            createHostBuffer(*m_context, qMax(kUniformChunkBytes, size),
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
    vmaFlushAllocation(m_context->allocator(), chosen->buffer.allocation(), start, size);
    chosen->used = start + size;
    *buffer = chosen->buffer.buffer();
    *offset = start;
    return true;
}

VkDescriptorSet VkRenderDevice::allocateDescriptorSet(VkDescriptorSetLayout layout, QString* error)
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
            m_context->vk().vkAllocateDescriptorSets(m_context->device(), &info, &set);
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

bool VkRenderDevice::addDescriptorPool(QString* error)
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
            m_context->vk().vkCreateDescriptorPool(m_context->device(), &info, nullptr, &pool),
            "vkCreateDescriptorPool", error))
    {
        return false;
    }
    m_descriptorPools.emplace_back(m_context->device(), m_context->vk().vkDestroyDescriptorPool,
                                   pool);
    return true;
}

bool VkRenderDevice::resolveTextures(const rhi::DrawCall& call, qint32 slotCount,
                                     QList<QSharedPointer<TextureObject>>* textures,
                                     QString* error) const
{
    textures->clear();
    textures->reserve(slotCount);
    for (qint32 slot = 0; slot < slotCount; ++slot)
    {
        const rhi::TextureHandle handle = call.textures.at(static_cast<size_t>(slot));
        if (!handle.isValid())
        {
            textures->append(m_defaultTexture);
            continue;
        }
        const QSharedPointer<TextureObject> texture = m_textures.value(handle.id);
        if (texture.isNull())
        {
            setError(error, QStringLiteral("纹理槽 %1 的句柄无效：%2").arg(slot).arg(handle.id));
            return false;
        }
        // 同一个图像不能既是颜色附件又被采样
        if (texture->ownerTarget != 0 && texture->ownerTarget == m_passTargetId)
        {
            setError(error, QStringLiteral("纹理槽 %1 采样了当前 pass 的目标").arg(slot));
            return false;
        }
        textures->append(texture);
    }
    return true;
}

void VkRenderDevice::resetFrame()
{
    for (UniformChunk& chunk : m_uniformChunks)
    {
        chunk.used = 0;
    }
    for (const DeviceObject<VkDescriptorPool>& pool : m_descriptorPools)
    {
        m_context->vk().vkResetDescriptorPool(m_context->device(), pool.get(), 0);
    }
    m_currentPool = 0;
    m_frameTextures.clear();
    m_frameTargets.clear();
    m_framePipelines.clear();
    m_frameBuffers.clear();
    m_recording = false;
}

/**
 * @brief 用 D3D11 共享纹理（NT 句柄）创建可渲染目标。
 * @param size 像素尺寸。
 * @param format 像素格式；只支持 Bgra8（与 D3D11/DComp 共享纹理一致）。
 * @param sharedHandle 共享纹理 NT 句柄；句柄归调用方所有，本目标不关闭它。
 * @param error 失败原因，可为 nullptr。
 * @return 句柄；设备未启用外部内存、导入失败或尺寸/格式非法时返回无效句柄。
 * @note 导入图像会被转换为 SHADER_READ_ONLY_OPTIMAL（render pass 的初始布局），
 *       只用于渲染；`readback()` 对它返回 false。
 */
rhi::TargetHandle VkRenderDevice::createImportedTarget(QSize size, rhi::PixelFormat format,
                                                       void* sharedHandle, QString* error)
{
    if (!rhi::validateRenderTarget(size, format, error))
    {
        return {};
    }
    if (format != rhi::PixelFormat::Bgra8)
    {
        setError(error, QStringLiteral("导入目标只支持 Bgra8"));
        return {};
    }
    if (sharedHandle == nullptr)
    {
        setError(error, QStringLiteral("导入目标的共享句柄为空"));
        return {};
    }
    if (!m_context->externalMemoryEnabled())
    {
        setError(error, QStringLiteral("Vulkan 设备未启用 Win32 外部内存扩展"));
        return {};
    }
    const VolkDeviceTable& vk = m_context->vk();
    const VkDevice device = m_context->device();
    const VkFormat vkFormat = toVkFormat(format);

    VkExternalMemoryImageCreateInfo externalInfo{};
    externalInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    externalInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.pNext = &externalInfo;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = vkFormat;
    imageInfo.extent = {static_cast<quint32>(size.width()), static_cast<quint32>(size.height()), 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    if (!checkResult(vk.vkCreateImage(device, &imageInfo, nullptr, &image), "vkCreateImage", error))
    {
        return {};
    }

    VkMemoryRequirements requirements{};
    vk.vkGetImageMemoryRequirements(device, image, &requirements);
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    vkGetPhysicalDeviceMemoryProperties(m_context->physicalDevice(), &memoryProperties);
    // 导入的 D3D11 纹理必须落在设备本地内存：优先 DEVICE_LOCAL，没有匹配才退回第一个可用类型
    quint32 memoryType = 0;
    bool foundType = false;
    for (quint32 index = 0; index < memoryProperties.memoryTypeCount; ++index)
    {
        if ((requirements.memoryTypeBits & (1U << index)) == 0U)
        {
            continue;
        }
        if (!foundType)
        {
            memoryType = index;
            foundType = true;
        }
        if ((memoryProperties.memoryTypes[index].propertyFlags &
             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0U)
        {
            memoryType = index;
            break;
        }
    }
    VkImportMemoryWin32HandleInfoKHR importInfo{};
    importInfo.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    importInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    importInfo.handle = static_cast<HANDLE>(sharedHandle);
    VkMemoryDedicatedAllocateInfo dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.pNext = &importInfo;
    dedicated.image = image;
    VkMemoryAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocateInfo.pNext = &dedicated;
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = memoryType;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (!checkResult(vk.vkAllocateMemory(device, &allocateInfo, nullptr, &memory),
                     "vkAllocateMemory（导入共享纹理）", error))
    {
        vk.vkDestroyImage(device, image, nullptr);
        return {};
    }
    if (!checkResult(vk.vkBindImageMemory(device, image, memory, 0), "vkBindImageMemory", error))
    {
        vk.vkFreeMemory(device, memory, nullptr);
        vk.vkDestroyImage(device, image, nullptr);
        return {};
    }

    // 导入的图像初始布局是 UNDEFINED：先转成「可被 render pass 以 SHADER_READ_ONLY_OPTIMAL
    // 作为 initialLayout 加载」的布局，否则 clear=nullopt 的 load pass 会在未定义布局上开始
    {
        const VkCommandBuffer cmd = m_context->beginOneShot(error);
        if (cmd == VK_NULL_HANDLE)
        {
            vk.vkFreeMemory(device, memory, nullptr);
            vk.vkDestroyImage(device, image, nullptr);
            return {};
        }
        LayoutTransition transition;
        transition.image = image;
        transition.from = VK_IMAGE_LAYOUT_UNDEFINED;
        transition.to = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        transition.srcAccess = 0;
        transition.dstAccess = VK_ACCESS_MEMORY_READ_BIT;
        transition.srcStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        transition.dstStage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        recordTransition(vk, cmd, transition);
        if (!m_context->endOneShot(cmd, error))
        {
            vk.vkFreeMemory(device, memory, nullptr);
            vk.vkDestroyImage(device, image, nullptr);
            return {};
        }
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = vkFormat;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (!checkResult(vk.vkCreateImageView(device, &viewInfo, nullptr, &view), "vkCreateImageView",
                     error))
    {
        vk.vkFreeMemory(device, memory, nullptr);
        vk.vkDestroyImage(device, image, nullptr);
        return {};
    }
    VkFramebufferCreateInfo framebufferInfo{};
    framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebufferInfo.renderPass = m_clearPassBgra.get();
    framebufferInfo.attachmentCount = 1;
    framebufferInfo.pAttachments = &view;
    framebufferInfo.width = static_cast<quint32>(size.width());
    framebufferInfo.height = static_cast<quint32>(size.height());
    framebufferInfo.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    if (!checkResult(vk.vkCreateFramebuffer(device, &framebufferInfo, nullptr, &framebuffer),
                     "vkCreateFramebuffer", error))
    {
        vk.vkDestroyImageView(device, view, nullptr);
        vk.vkFreeMemory(device, memory, nullptr);
        vk.vkDestroyImage(device, image, nullptr);
        return {};
    }

    auto object = QSharedPointer<TargetObject>::create();
    object->imported.device = device;
    object->imported.image = image;
    object->imported.memory = memory;
    object->imported.destroyImage = vk.vkDestroyImage;
    object->imported.freeMemory = vk.vkFreeMemory;
    object->view = DeviceObject<VkImageView>(device, vk.vkDestroyImageView, view);
    object->framebuffer = DeviceObject<VkFramebuffer>(device, vk.vkDestroyFramebuffer, framebuffer);
    object->size = size;
    object->format = format;
    const quint32 id = nextId();
    m_targets.insert(id, object);
    return rhi::TargetHandle{id};
}

/**
 * @brief 提交本帧已录制的全部 pass 并等待 GPU 完成，不回读。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；没有待提交内容时也是 true。
 */
}  // namespace my_dock::wallpaper::vulkan
