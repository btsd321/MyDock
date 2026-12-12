/**
 * @file   VkResources.hpp
 * @brief  Vulkan 后端的资源对象与构建函数：纹理（staging 上传 + mip）、离屏渲染目标、
 *         render pass、采样器、主机可见缓冲与图像布局转换。
 *
 * @details
 * 图像布局约定：纹理与渲染目标在两次使用之间一律处于 `SHADER_READ_ONLY_OPTIMAL`。
 * - 纹理上传结束时转换到该布局；
 * - 渲染目标创建时清成全零并转换到该布局；render pass 的 finalLayout 也是该布局，
 *   因此下一个 pass 可以直接采样上一个 pass 的输出；
 * - 回读时临时转换到 `TRANSFER_SRC_OPTIMAL`，复制完再转回。
 *
 * @note 内部头：只允许 `scene/vulkan/` 下的 .cpp 包含。
 */
#pragma once

#include <QSharedPointer>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <optional>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/common/render/vulkan/VkContext.hpp"
#include "wallpaper/common/render/vulkan/VkHandles.hpp"

namespace my_dock::wallpaper::vulkan
{
/// 渲染目标与回读使用的像素格式。
inline constexpr VkFormat kTargetFormat = VK_FORMAT_R8G8B8A8_UNORM;

/**
 * @brief 一张可采样纹理（普通纹理或渲染目标的采样视图）。
 */
struct TextureObject
{
    AllocatedImage image;                 ///< 图像与内存；渲染目标的采样纹理由目标持有，这里为空
    DeviceObject<VkImageView> ownedView;  ///< 自己拥有的视图；渲染目标的采样纹理这里为空
    /// 采样用视图：普通纹理等于 `ownedView`，渲染目标纹理借用 `TargetObject::view`
    VkImageView view{VK_NULL_HANDLE};
    VkSampler sampler{VK_NULL_HANDLE};  ///< 采样器（设备缓存，不拥有）
    quint32 ownerTarget{0};             ///< 所属渲染目标 id；普通纹理为 0
};

/**
 * @brief 一个顶点 / 索引缓冲（主机可见、持久映射，创建时上传一次）。
 */
struct BufferObject
{
    AllocatedBuffer buffer;                         ///< 缓冲与内存
    rhi::BufferKind kind{rhi::BufferKind::Vertex};  ///< 用途（顶点或 16 位索引）
};

/**
 * @brief 外部导入的图像与内存（不属于 VMA，随本结构析构销毁）。
 */
struct ImportedImage
{
    VkDevice device{VK_NULL_HANDLE};           ///< 所属设备
    VkImage image{VK_NULL_HANDLE};             ///< 导入的图像（来自 D3D11 共享纹理）
    VkDeviceMemory memory{VK_NULL_HANDLE};     ///< 导入的专用分配
    PFN_vkDestroyImage destroyImage{nullptr};  ///< 销毁函数
    PFN_vkFreeMemory freeMemory{nullptr};      ///< 释放函数

    /// @brief 销毁导入的图像与内存；空句柄是空操作。
    /// @note 必须在 image view / framebuffer 之后析构：`TargetObject` 把本成员声明在它们之前。
    ~ImportedImage()
    {
        if (image != VK_NULL_HANDLE && destroyImage != nullptr)
        {
            destroyImage(device, image, nullptr);
        }
        if (memory != VK_NULL_HANDLE && freeMemory != nullptr)
        {
            freeMemory(device, memory, nullptr);
        }
    }

    ImportedImage() = default;
    ImportedImage(const ImportedImage&) = delete;
    ImportedImage& operator=(const ImportedImage&) = delete;
    ImportedImage(ImportedImage&&) = delete;
    ImportedImage& operator=(ImportedImage&&) = delete;
};

/**
 * @brief 一个离屏渲染目标。
 */
struct TargetObject
{
    AllocatedImage image;                              ///< 颜色图像（自有目标；导入目标为空）
    ImportedImage imported;                            ///< 导入的外部图像（外部目标；自有目标为空）
    DeviceObject<VkImageView> view;                    ///< 颜色视图（同时用于采样）
    DeviceObject<VkFramebuffer> framebuffer;           ///< 帧缓冲
    QSize size;                                        ///< 像素尺寸
    rhi::PixelFormat format{rhi::PixelFormat::Rgba8};  ///< 像素格式（外部导入目标为 Bgra8）
    quint32 textureId{0};                              ///< 对应的采样纹理 id
    AllocatedBuffer readback;                          ///< 回读缓冲（首次回读时创建）
};

/**
 * @brief 一次图像布局转换的参数。
 */
struct LayoutTransition
{
    VkImage image{VK_NULL_HANDLE};                                        ///< 图像
    VkImageLayout from{VK_IMAGE_LAYOUT_UNDEFINED};                        ///< 原布局
    VkImageLayout to{VK_IMAGE_LAYOUT_UNDEFINED};                          ///< 新布局
    VkAccessFlags srcAccess{0};                                           ///< 之前的访问
    VkAccessFlags dstAccess{0};                                           ///< 之后的访问
    VkPipelineStageFlags srcStage{VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT};     ///< 之前的阶段
    VkPipelineStageFlags dstStage{VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT};  ///< 之后的阶段
    quint32 baseMip{0};                                                   ///< 起始 mip
    quint32 mipCount{1};                                                  ///< mip 数
};

/**
 * @brief 把 rhi 像素格式映射成 Vulkan 格式。
 * @param format 像素格式。
 * @return Vulkan 格式（UNORM，不做 sRGB 转换）。
 */
VkFormat toVkFormat(rhi::PixelFormat format);

/**
 * @brief 录制一次图像布局转换。
 * @param vk 设备函数表。
 * @param cmd 录制中的命令缓冲。
 * @param transition 转换参数。
 */
void recordTransition(const VolkDeviceTable& vk, VkCommandBuffer cmd,
                      const LayoutTransition& transition);

/**
 * @brief 创建持久映射的主机可见缓冲。
 * @param context 上下文。
 * @param size 字节数（大于 0）。
 * @param usage 缓冲用途。
 * @param readback true 表示主机随机读（回读），false 表示主机顺序写（staging / uniform）。
 * @param error 失败原因，可为 nullptr。
 * @return 缓冲；分配或映射失败返回 nullopt。
 */
std::optional<AllocatedBuffer> createHostBuffer(VkContext& context, VkDeviceSize size,
                                                VkBufferUsageFlags usage, bool readback,
                                                QString* error);

/**
 * @brief 创建单颜色附件的 render pass。
 * @param context 上下文。
 * @param clear true 时 loadOp 为 CLEAR（初始布局 UNDEFINED），false 时为 LOAD
 *        （初始布局 SHADER_READ_ONLY_OPTIMAL）；两者互相兼容，管线与帧缓冲可以混用。
 * @param error 失败原因，可为 nullptr。
 * @param format 颜色附件格式：必须与帧缓冲附件、管线目标格式一致（导入目标用 Bgra8）。
 * @return render pass；失败时 `get()` 为 VK_NULL_HANDLE。
 */
DeviceObject<VkRenderPass> createRenderPass(VkContext& context, bool clear, QString* error,
                                            VkFormat format = kTargetFormat);

/**
 * @brief 创建采样器。
 * @param context 上下文。
 * @param address 寻址方式。
 * @param linear true 为线性过滤（含 mip 间线性），false 为最近邻。
 * @param error 失败原因，可为 nullptr。
 * @return 采样器；失败时 `get()` 为 VK_NULL_HANDLE。
 */
DeviceObject<VkSampler> createSampler(VkContext& context, rhi::AddressMode address, bool linear,
                                      QString* error);

/**
 * @brief 创建纹理并经 staging 缓冲上传 mip（同步完成）。
 * @param context 上下文。
 * @param desc 已校验的纹理描述。
 * @param data 已校验的 mip 数据（级数等于 `desc.mipLevels`，或生成 mip 时只有第 0 级）。
 * @param sampler 采样器（不转移所有权）。
 * @param error 失败原因，可为 nullptr。
 * @return 纹理对象；失败返回空指针。
 * @note 图像级数取 `desc.mipLevels` 与 `data.mips.size()` 的较大值：多出来的级用 blit 逐级
 *       生成；格式不支持线性 blit 时只保留数据提供的级别并记日志。
 */
QSharedPointer<TextureObject> createTextureObject(VkContext& context, const rhi::TextureDesc& desc,
                                                  const rhi::TextureData& data, VkSampler sampler,
                                                  QString* error);

/**
 * @brief 创建渲染目标（图像、视图、帧缓冲），并清成全零。
 * @param context 上下文。
 * @param size 已校验的像素尺寸。
 * @param renderPass 用于创建帧缓冲的 render pass。
 * @param error 失败原因，可为 nullptr。
 * @return 目标对象（`textureId` 由调用方填写）；失败返回空指针。
 */
QSharedPointer<TargetObject> createTargetObject(VkContext& context, QSize size,
                                                VkRenderPass renderPass, QString* error);
}  // namespace my_dock::wallpaper::vulkan
