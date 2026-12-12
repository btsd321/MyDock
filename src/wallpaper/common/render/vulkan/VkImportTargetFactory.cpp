/**
 * @file   VkImportTargetFactory.cpp
 * @brief  把 D3D11 共享纹理导入成 Vulkan 渲染目标的实现。
 */
// Win32 平台的 Vulkan 外部内存结构（VkImportMemoryWin32HandleInfoKHR 等）只在定义该宏时可见。
// 只在本 TU 定义：VMA 的头看到该宏会引用 volk 设备表里没有的 Win32 入口（VmaUsage.cpp
// 会编译失败）。
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif

#include "wallpaper/common/render/rhi/RenderValidation.hpp"
#include "wallpaper/common/render/vulkan/VkCommon.hpp"
#include "wallpaper/common/render/vulkan/VkHandles.hpp"
#include "wallpaper/common/render/vulkan/VkImportTargetFactory.hpp"
#include "wallpaper/common/render/vulkan/VkResources.hpp"
#include "wallpaper/common/render/vulkan/detail/VkDeviceSupport.hpp"

namespace my_dock::wallpaper::vulkan
{
using namespace detail;

/**
 * @brief 构造。
 * @param context Vulkan 上下文（非拥有）。
 */
VkImportTargetFactory::VkImportTargetFactory(VkContext& context) : m_context(context)
{
}

QSharedPointer<TargetObject> VkImportTargetFactory::create(const Request& request) const
{
    if (!validate(request))
    {
        return {};
    }
    const VolkDeviceTable& vk = m_context.vk();
    const VkDevice device = m_context.device();
    const ImageSpec imageSpec{request.size, toVkFormat(request.format)};

    VkImage image = VK_NULL_HANDLE;
    if (!createExternalImage(imageSpec, &image, request.error))
    {
        return {};
    }

    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (!importSharedMemory(request, image, &memory, request.error))
    {
        vk.vkDestroyImage(device, image, nullptr);
        return {};
    }

    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    const ViewSpec viewSpec{image, imageSpec, request.clearPass};
    if (!createViewAndFramebuffer(viewSpec, &view, &framebuffer, request.error))
    {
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
    object->size = request.size;
    object->format = request.format;
    return object;
}

bool VkImportTargetFactory::validate(const Request& request) const
{
    if (!rhi::validateRenderTarget(request.size, request.format, request.error))
    {
        return false;
    }
    if (request.format != rhi::PixelFormat::Bgra8)
    {
        setError(request.error, QStringLiteral("导入目标只支持 Bgra8"));
        return false;
    }
    if (request.sharedHandle == nullptr)
    {
        setError(request.error, QStringLiteral("导入目标的共享句柄为空"));
        return false;
    }
    if (!m_context.externalMemoryEnabled())
    {
        setError(request.error, QStringLiteral("Vulkan 设备未启用 Win32 外部内存扩展"));
        return false;
    }
    return true;
}

bool VkImportTargetFactory::createExternalImage(const ImageSpec& spec, VkImage* out,
                                                QString* error) const
{
    const VolkDeviceTable& vk = m_context.vk();
    const VkDevice device = m_context.device();
    VkExternalMemoryImageCreateInfo externalInfo{};
    externalInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    externalInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.pNext = &externalInfo;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = spec.format;
    imageInfo.extent = {static_cast<quint32>(spec.size.width()),
                        static_cast<quint32>(spec.size.height()), 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return checkResult(vk.vkCreateImage(device, &imageInfo, nullptr, out), "vkCreateImage", error);
}

quint32 VkImportTargetFactory::pickMemoryType(const VkMemoryRequirements& requirements) const
{
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    vkGetPhysicalDeviceMemoryProperties(m_context.physicalDevice(), &memoryProperties);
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
    return memoryType;
}

bool VkImportTargetFactory::importSharedMemory(const Request& request, VkImage image,
                                               VkDeviceMemory* out, QString* error) const
{
    const VolkDeviceTable& vk = m_context.vk();
    const VkDevice device = m_context.device();
    VkMemoryRequirements requirements{};
    vk.vkGetImageMemoryRequirements(device, image, &requirements);
    VkImportMemoryWin32HandleInfoKHR importInfo{};
    importInfo.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    importInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    importInfo.handle = static_cast<HANDLE>(request.sharedHandle);
    VkMemoryDedicatedAllocateInfo dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.pNext = &importInfo;
    dedicated.image = image;
    VkMemoryAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocateInfo.pNext = &dedicated;
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = pickMemoryType(requirements);
    if (!checkResult(vk.vkAllocateMemory(device, &allocateInfo, nullptr, out),
                     "vkAllocateMemory（导入共享纹理）", error))
    {
        return false;
    }
    if (!checkResult(vk.vkBindImageMemory(device, image, *out, 0), "vkBindImageMemory", error))
    {
        vk.vkFreeMemory(device, *out, nullptr);
        *out = VK_NULL_HANDLE;
        return false;
    }
    // 导入的图像初始布局是 UNDEFINED：先转成「可被 render pass 以 SHADER_READ_ONLY_OPTIMAL
    // 作为 initialLayout 加载」的布局，否则 clear=nullopt 的 load pass 会在未定义布局上开始
    if (!transitionToSampled(image, error))
    {
        vk.vkFreeMemory(device, *out, nullptr);
        *out = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool VkImportTargetFactory::transitionToSampled(VkImage image, QString* error) const
{
    const VolkDeviceTable& vk = m_context.vk();
    const VkCommandBuffer cmd = m_context.beginOneShot(error);
    if (cmd == VK_NULL_HANDLE)
    {
        return false;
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
    return m_context.endOneShot(cmd, error);
}

bool VkImportTargetFactory::createViewAndFramebuffer(const ViewSpec& spec, VkImageView* outView,
                                                     VkFramebuffer* outFramebuffer,
                                                     QString* error) const
{
    const VolkDeviceTable& vk = m_context.vk();
    const VkDevice device = m_context.device();
    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = spec.image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = spec.target.format;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (!checkResult(vk.vkCreateImageView(device, &viewInfo, nullptr, outView), "vkCreateImageView",
                     error))
    {
        return false;
    }
    VkFramebufferCreateInfo framebufferInfo{};
    framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebufferInfo.renderPass = spec.clearPass;
    framebufferInfo.attachmentCount = 1;
    framebufferInfo.pAttachments = outView;
    framebufferInfo.width = static_cast<quint32>(spec.target.size.width());
    framebufferInfo.height = static_cast<quint32>(spec.target.size.height());
    framebufferInfo.layers = 1;
    if (!checkResult(vk.vkCreateFramebuffer(device, &framebufferInfo, nullptr, outFramebuffer),
                     "vkCreateFramebuffer", error))
    {
        vk.vkDestroyImageView(device, *outView, nullptr);
        *outView = VK_NULL_HANDLE;
        return false;
    }
    return true;
}
}  // namespace my_dock::wallpaper::vulkan
