/**
 * @file   VkResources.cpp
 * @brief  VkResources 实现：图像 / 视图 / 缓冲分配、staging 上传、blit 生成 mip、
 *         render pass 与采样器创建。
 *
 * @note 上传与目标初始化都走 `VkContext::beginOneShot()` / `endOneShot()` 同步提交；
 *       命令缓冲末尾的布局转换屏障同时保证之后的提交能看到上传结果。
 */
#include <QList>
#include <QLoggingCategory>
#include <array>
#include <cstring>

#include "wallpaper/common/render/rhi/RenderValidation.hpp"
#include "wallpaper/common/render/vulkan/VkResources.hpp"

namespace my_dock::wallpaper::vulkan
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcVkResources, "mydock.wallpaper.scene.vulkan")

/// staging 缓冲里每级 mip 的起始偏移对齐（覆盖 BC 块 16 字节与 4 字节复制对齐要求）。
constexpr VkDeviceSize kStagingAlign = 16;

/**
 * @brief 图像创建参数。
 */
struct ImageSpec
{
    VkFormat format{VK_FORMAT_R8G8B8A8_UNORM};  ///< 格式
    QSize size;                                 ///< 第 0 级尺寸
    quint32 mipLevels{1};                       ///< mip 级数
    VkImageUsageFlags usage{0};                 ///< 用途
};

/**
 * @brief 把值向上对齐。
 * @param value 值。
 * @param align 对齐（正数）。
 * @return 对齐后的值。
 */
VkDeviceSize alignUp(VkDeviceSize value, VkDeviceSize align)
{
    return ((value + align - 1) / align) * align;
}

/**
 * @brief 用 VMA 创建设备本地的 2D 图像。
 * @param context 上下文。
 * @param spec 创建参数。
 * @param error 失败原因，可为 nullptr。
 * @return 图像；失败返回 nullopt。
 */
std::optional<AllocatedImage> createImage(VkContext& context, const ImageSpec& spec, QString* error)
{
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = spec.format;
    info.extent = {static_cast<quint32>(spec.size.width()),
                   static_cast<quint32>(spec.size.height()), 1};
    info.mipLevels = spec.mipLevels;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = spec.usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    if (!checkResult(
            vmaCreateImage(context.allocator(), &info, &allocInfo, &image, &allocation, nullptr),
            "vmaCreateImage", error))
    {
        return std::nullopt;
    }
    return AllocatedImage(context.allocator(), image, allocation);
}

/**
 * @brief 创建覆盖全部 mip 的 2D 颜色视图。
 * @param context 上下文。
 * @param image 图像。
 * @param format 格式。
 * @param mipLevels mip 级数。
 * @param error 失败原因，可为 nullptr。
 * @return 视图；失败时 `get()` 为 VK_NULL_HANDLE。
 */
DeviceObject<VkImageView> createView(VkContext& context, VkImage image, VkFormat format,
                                     quint32 mipLevels, QString* error)
{
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mipLevels, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (!checkResult(context.vk().vkCreateImageView(context.device(), &info, nullptr, &view),
                     "vkCreateImageView", error))
    {
        return {};
    }
    return DeviceObject<VkImageView>(context.device(), context.vk().vkDestroyImageView, view);
}

/**
 * @brief 判断格式能否用线性 blit 生成 mip。
 * @param context 上下文。
 * @param format 格式。
 * @return 支持 blit 源 / 目标与线性过滤时返回 true。
 */
bool canBlitMips(const VkContext& context, VkFormat format)
{
    constexpr VkFormatFeatureFlags kNeeded = VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                                             VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                             VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    return (context.formatFeatures(format) & kNeeded) == kNeeded;
}

/**
 * @brief 录制 blit 逐级生成 mip，并把全部级别转换到 SHADER_READ_ONLY_OPTIMAL。
 * @param vk 设备函数表。
 * @param cmd 命令缓冲。
 * @param image 图像（全部级别处于 TRANSFER_DST_OPTIMAL，第 0 级已有数据）。
 * @param size 第 0 级尺寸。
 * @param levels mip 级数（至少 2）。
 */
void recordMipChain(const VolkDeviceTable& vk, VkCommandBuffer cmd, VkImage image, QSize size,
                    quint32 levels)
{
    for (quint32 level = 1; level < levels; ++level)
    {
        LayoutTransition toSource;
        toSource.image = image;
        toSource.from = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toSource.to = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toSource.srcAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
        toSource.dstAccess = VK_ACCESS_TRANSFER_READ_BIT;
        toSource.srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        toSource.dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        toSource.baseMip = level - 1;
        recordTransition(vk, cmd, toSource);

        const QSize src = rhi::mipSize(size, static_cast<qint32>(level - 1));
        const QSize dst = rhi::mipSize(size, static_cast<qint32>(level));
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1};
        blit.srcOffsets[1] = {src.width(), src.height(), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        blit.dstOffsets[1] = {dst.width(), dst.height(), 1};
        vk.vkCmdBlitImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    // 前 levels-1 级是 blit 源，最后一级只被写过：分两段转到可采样布局
    LayoutTransition sources;
    sources.image = image;
    sources.from = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    sources.to = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    sources.srcAccess = VK_ACCESS_TRANSFER_READ_BIT;
    sources.dstAccess = VK_ACCESS_SHADER_READ_BIT;
    sources.srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    sources.dstStage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    sources.mipCount = levels - 1;
    recordTransition(vk, cmd, sources);

    LayoutTransition last = sources;
    last.from = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    last.srcAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
    last.baseMip = levels - 1;
    last.mipCount = 1;
    recordTransition(vk, cmd, last);
}

/**
 * @brief 把 mip 数据经 staging 缓冲复制进图像，并转换到可采样布局。
 * @param context 上下文。
 * @param image 目标图像（UNDEFINED 布局）。
 * @param desc 纹理描述。
 * @param data mip 数据（级数等于 data.mips.size()）。
 * @param levels 图像的 mip 级数；大于数据级数时用 blit 生成其余级别。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool uploadLevels(VkContext& context, VkImage image, const rhi::TextureDesc& desc,
                  const rhi::TextureData& data, quint32 levels, QString* error)
{
    // 图像级数必须覆盖全部提供的数据：否则 vkCmdCopyBufferToImage 会引用图像上不存在的级别
    // （非法用法）。反过来提供的数据少于图像级数是正常情况，其余级别由 recordMipChain() 生成。
    if (data.mips.isEmpty() || static_cast<quint32>(data.mips.size()) > levels)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("纹理 mip 数据级数非法：%1 级数据，图像 %2 级")
                         .arg(static_cast<qlonglong>(data.mips.size()))
                         .arg(levels);
        }
        return false;
    }
    QList<VkDeviceSize> offsets;
    VkDeviceSize total = 0;
    for (const QByteArray& mip : data.mips)
    {
        total = alignUp(total, kStagingAlign);
        offsets.append(total);
        total += static_cast<VkDeviceSize>(mip.size());
    }
    std::optional<AllocatedBuffer> staging =
        createHostBuffer(context, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false, error);
    if (!staging.has_value())
    {
        return false;
    }
    auto* base = static_cast<char*>(staging->mapped());
    QList<VkBufferImageCopy> regions;
    for (qsizetype level = 0; level < data.mips.size(); ++level)
    {
        const QByteArray& mip = data.mips.at(level);
        std::memcpy(base + offsets.at(level), mip.constData(), static_cast<size_t>(mip.size()));
        const QSize extent = rhi::mipSize(desc.size, static_cast<qint32>(level));
        VkBufferImageCopy region{};
        region.bufferOffset = offsets.at(level);
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, static_cast<quint32>(level), 0, 1};
        region.imageExtent = {static_cast<quint32>(extent.width()),
                              static_cast<quint32>(extent.height()), 1};
        regions.append(region);
    }
    // staging 写入对设备可见；这一步失败（例如设备丢失）时下面的复制读到的可能是旧数据，
    // 必须像其它 Vulkan 调用一样把结果报出去
    if (!checkResult(
            vmaFlushAllocation(context.allocator(), staging->allocation(), 0, VK_WHOLE_SIZE),
            "vmaFlushAllocation", error))
    {
        return false;
    }

    const VkCommandBuffer cmd = context.beginOneShot(error);
    if (cmd == VK_NULL_HANDLE)
    {
        return false;
    }
    const VolkDeviceTable& vk = context.vk();
    LayoutTransition toDst;
    toDst.image = image;
    toDst.to = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toDst.dstAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
    toDst.dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    toDst.mipCount = levels;
    recordTransition(vk, cmd, toDst);
    vk.vkCmdCopyBufferToImage(cmd, staging->buffer(), image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              static_cast<quint32>(regions.size()), regions.constData());
    if (levels > static_cast<quint32>(data.mips.size()))
    {
        recordMipChain(vk, cmd, image, desc.size, levels);
    }
    else
    {
        LayoutTransition toRead;
        toRead.image = image;
        toRead.from = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toRead.to = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toRead.srcAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
        toRead.dstAccess = VK_ACCESS_SHADER_READ_BIT;
        toRead.srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        toRead.dstStage =
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        toRead.mipCount = levels;
        recordTransition(vk, cmd, toRead);
    }
    // endOneShot 等待完成后 staging 才随作用域释放
    return context.endOneShot(cmd, error);
}

/**
 * @brief 把新建的渲染目标清成全零并转换到可采样布局。
 * @param context 上下文。
 * @param image 目标图像（UNDEFINED 布局）。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool clearNewTarget(VkContext& context, VkImage image, QString* error)
{
    const VkCommandBuffer cmd = context.beginOneShot(error);
    if (cmd == VK_NULL_HANDLE)
    {
        return false;
    }
    const VolkDeviceTable& vk = context.vk();
    LayoutTransition toDst;
    toDst.image = image;
    toDst.to = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toDst.dstAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
    toDst.dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    recordTransition(vk, cmd, toDst);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk.vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
    LayoutTransition toRead;
    toRead.image = image;
    toRead.from = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toRead.to = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toRead.srcAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
    toRead.dstAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    toRead.srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    toRead.dstStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    recordTransition(vk, cmd, toRead);
    return context.endOneShot(cmd, error);
}
}  // namespace

VkFormat toVkFormat(rhi::PixelFormat format)
{
    switch (format)
    {
        case rhi::PixelFormat::Bc1:
            return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case rhi::PixelFormat::Bc2:
            return VK_FORMAT_BC2_UNORM_BLOCK;
        case rhi::PixelFormat::Bc3:
            return VK_FORMAT_BC3_UNORM_BLOCK;
        case rhi::PixelFormat::R8:
            return VK_FORMAT_R8_UNORM;
        case rhi::PixelFormat::Rg8:
            return VK_FORMAT_R8G8_UNORM;
        case rhi::PixelFormat::Bgra8:
            return VK_FORMAT_B8G8R8A8_UNORM;
        case rhi::PixelFormat::Rgba8:
        default:
            return VK_FORMAT_R8G8B8A8_UNORM;
    }
}

void recordTransition(const VolkDeviceTable& vk, VkCommandBuffer cmd,
                      const LayoutTransition& transition)
{
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = transition.srcAccess;
    barrier.dstAccessMask = transition.dstAccess;
    barrier.oldLayout = transition.from;
    barrier.newLayout = transition.to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = transition.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, transition.baseMip, transition.mipCount,
                                0, 1};
    vk.vkCmdPipelineBarrier(cmd, transition.srcStage, transition.dstStage, 0, 0, nullptr, 0,
                            nullptr, 1, &barrier);
}

std::optional<AllocatedBuffer> createHostBuffer(VkContext& context, VkDeviceSize size,
                                                VkBufferUsageFlags usage, bool readback,
                                                QString* error)
{
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                      (readback ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT
                                : VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VmaAllocationInfo result{};
    if (!checkResult(
            vmaCreateBuffer(context.allocator(), &info, &allocInfo, &buffer, &allocation, &result),
            "vmaCreateBuffer", error))
    {
        return std::nullopt;
    }
    if (result.pMappedData == nullptr)
    {
        vmaDestroyBuffer(context.allocator(), buffer, allocation);
        if (error != nullptr)
        {
            *error = QStringLiteral("主机可见缓冲映射失败");
        }
        return std::nullopt;
    }
    return AllocatedBuffer(context.allocator(), buffer, allocation, result.pMappedData, size);
}

DeviceObject<VkRenderPass> createRenderPass(VkContext& context, bool clear, QString* error,
                                            VkFormat format)
{
    VkAttachmentDescription attachment{};
    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout =
        clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;

    // 进入：等之前的采样 / 回读 / 写入完成；离开：写入对之后的采样与回读可见
    std::array<VkSubpassDependency, 2> dependencies{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                   VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = static_cast<quint32>(dependencies.size());
    info.pDependencies = dependencies.data();
    VkRenderPass pass = VK_NULL_HANDLE;
    if (!checkResult(context.vk().vkCreateRenderPass(context.device(), &info, nullptr, &pass),
                     "vkCreateRenderPass", error))
    {
        return {};
    }
    return DeviceObject<VkRenderPass>(context.device(), context.vk().vkDestroyRenderPass, pass);
}

DeviceObject<VkSampler> createSampler(VkContext& context, rhi::AddressMode address, bool linear,
                                      QString* error)
{
    const VkFilter filter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    const VkSamplerAddressMode mode = address == rhi::AddressMode::Repeat
                                          ? VK_SAMPLER_ADDRESS_MODE_REPEAT
                                          : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = filter;
    info.minFilter = filter;
    info.mipmapMode = linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = mode;
    info.addressModeV = mode;
    info.addressModeW = mode;
    info.maxLod = VK_LOD_CLAMP_NONE;
    info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    VkSampler sampler = VK_NULL_HANDLE;
    if (!checkResult(context.vk().vkCreateSampler(context.device(), &info, nullptr, &sampler),
                     "vkCreateSampler", error))
    {
        return {};
    }
    return DeviceObject<VkSampler>(context.device(), context.vk().vkDestroySampler, sampler);
}

QSharedPointer<TextureObject> createTextureObject(VkContext& context, const rhi::TextureDesc& desc,
                                                  const rhi::TextureData& data, VkSampler sampler,
                                                  QString* error)
{
    const VkFormat format = toVkFormat(desc.format);
    // 级数取「描述要求的」与「实际提供的」较大值：copy 必须覆盖全部提供的数据级别，
    // 描述多出来的级别由 blit 生成。校验保证两者要么相等、要么生成 mip 时只提供第 0 级，
    // 这里把不变量就地固定下来，避免 uploadLevels() 与图像级数各按各的假设走。
    const quint32 supplied = static_cast<quint32>(data.mips.size());
    const quint32 requested = static_cast<quint32>(qMax<qint32>(1, desc.mipLevels));
    // 图像至少要有一级：数据为空时也先用 1 级建图，随后 uploadLevels() 会以「没有 mip 数据」失败
    quint32 levels = qMax(requested, qMax(supplied, quint32{1}));
    // 是否需要生成级别取决于图像级数是否多于数据级数，而不是只看 desc.generateMipmaps
    if (levels > supplied && !canBlitMips(context, format))
    {
        qCInfo(lcVkResources) << "格式不支持线性 blit，纹理只保留提供的" << supplied << "级 mip";
        levels = qMax(supplied, quint32{1});
    }
    const bool generate = levels > supplied;
    ImageSpec spec;
    spec.format = format;
    spec.size = desc.size;
    spec.mipLevels = levels;
    spec.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 (generate ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0U);
    std::optional<AllocatedImage> image = createImage(context, spec, error);
    if (!image.has_value() || !uploadLevels(context, image->image(), desc, data, levels, error))
    {
        return {};
    }
    DeviceObject<VkImageView> view = createView(context, image->image(), format, levels, error);
    if (view.get() == VK_NULL_HANDLE)
    {
        return {};
    }
    auto object = QSharedPointer<TextureObject>::create();
    object->image = std::move(*image);
    object->ownedView = std::move(view);
    object->view = object->ownedView.get();
    object->sampler = sampler;
    return object;
}

QSharedPointer<TargetObject> createTargetObject(VkContext& context, QSize size,
                                                VkRenderPass renderPass, QString* error)
{
    ImageSpec spec;
    spec.format = kTargetFormat;
    spec.size = size;
    spec.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    std::optional<AllocatedImage> image = createImage(context, spec, error);
    if (!image.has_value() || !clearNewTarget(context, image->image(), error))
    {
        return {};
    }
    DeviceObject<VkImageView> view = createView(context, image->image(), kTargetFormat, 1, error);
    if (view.get() == VK_NULL_HANDLE)
    {
        return {};
    }
    const VkImageView attachment = view.get();
    VkFramebufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    info.renderPass = renderPass;
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.width = static_cast<quint32>(size.width());
    info.height = static_cast<quint32>(size.height());
    info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    if (!checkResult(
            context.vk().vkCreateFramebuffer(context.device(), &info, nullptr, &framebuffer),
            "vkCreateFramebuffer", error))
    {
        return {};
    }
    auto object = QSharedPointer<TargetObject>::create();
    object->image = std::move(*image);
    object->view = std::move(view);
    object->framebuffer = DeviceObject<VkFramebuffer>(
        context.device(), context.vk().vkDestroyFramebuffer, framebuffer);
    object->size = size;
    return object;
}
}  // namespace my_dock::wallpaper::vulkan
