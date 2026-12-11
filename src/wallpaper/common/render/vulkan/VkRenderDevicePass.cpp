/**
 * @file   VkRenderDevicePass.cpp
 * @brief   Vulkan 设备的渲染通道：开始通道、绘制、结束通道与回读。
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
bool VkRenderDevice::beginPass(rhi::TargetHandle target, std::optional<QColor> clear)
{
    if (!m_passTarget.isNull())
    {
        qCWarning(lcVkDevice) << "beginPass：上一个 pass 尚未结束";
        return false;
    }
    const QSharedPointer<TargetObject> object = m_targets.value(target.id);
    if (object.isNull())
    {
        qCWarning(lcVkDevice) << "beginPass：渲染目标无效" << target.id;
        return false;
    }
    QString error;
    if (!ensureRecording(&error))
    {
        qCWarning(lcVkDevice).noquote() << "beginPass：" << error;
        return false;
    }

    VkClearValue clearValue{};
    if (clear.has_value())
    {
        // 目标是预乘 alpha，清屏色同样按预乘写入
        const float alpha = static_cast<float>(clear->alphaF());
        clearValue.color.float32[0] = static_cast<float>(clear->redF()) * alpha;
        clearValue.color.float32[1] = static_cast<float>(clear->greenF()) * alpha;
        clearValue.color.float32[2] = static_cast<float>(clear->blueF()) * alpha;
        clearValue.color.float32[3] = alpha;
    }
    const quint32 width = static_cast<quint32>(object->size.width());
    const quint32 height = static_cast<quint32>(object->size.height());
    VkRenderPassBeginInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    const bool bgra = object->format == rhi::PixelFormat::Bgra8;
    info.renderPass = clear.has_value() ? (bgra ? m_clearPassBgra.get() : m_clearPass.get())
                                        : (bgra ? m_loadPassBgra.get() : m_loadPass.get());
    info.framebuffer = object->framebuffer.get();
    info.renderArea = {{0, 0}, {width, height}};
    info.clearValueCount = clear.has_value() ? 1U : 0U;
    info.pClearValues = clear.has_value() ? &clearValue : nullptr;
    const VolkDeviceTable& vk = m_context->vk();
    vk.vkCmdBeginRenderPass(m_frameCmd, &info, VK_SUBPASS_CONTENTS_INLINE);

    // 视口与 rhi 契约一致：y 向下、深度 0..1，不翻转
    VkViewport viewport{};
    viewport.width = static_cast<float>(width);
    viewport.height = static_cast<float>(height);
    viewport.maxDepth = 1.0F;
    vk.vkCmdSetViewport(m_frameCmd, 0, 1, &viewport);
    const VkRect2D scissor{{0, 0}, {width, height}};
    vk.vkCmdSetScissor(m_frameCmd, 0, 1, &scissor);

    m_passTarget = object;
    m_passTargetId = target.id;
    m_frameTargets.append(object);
    return true;
}

void VkRenderDevice::draw(const rhi::DrawCall& call)
{
    if (m_passTarget.isNull())
    {
        qCWarning(lcVkDevice) << "draw：不在 pass 内，跳过";
        return;
    }
    const QSharedPointer<PipelineObject> pipeline = m_pipelines.value(call.pipeline.id);
    if (pipeline.isNull())
    {
        qCWarning(lcVkDevice) << "draw：管线无效，跳过" << call.pipeline.id;
        return;
    }
    QString error;
    if (!rhi::validateDrawCall(call, pipeline->uniformBlockBytes, &error))
    {
        qCWarning(lcVkDevice).noquote() << "draw：" << error;
        return;
    }
    QList<QSharedPointer<TextureObject>> textures;
    if (!resolveTextures(call, pipeline->textureSlotCount, &textures, &error))
    {
        qCWarning(lcVkDevice).noquote() << "draw：" << error;
        return;
    }
    VkBuffer uniformBuffer = VK_NULL_HANDLE;
    VkDeviceSize uniformOffset = 0;
    if (pipeline->uniformBlockBytes > 0 &&
        !allocateUniform(call.uniformData, &uniformBuffer, &uniformOffset, &error))
    {
        qCWarning(lcVkDevice).noquote() << "draw：" << error;
        return;
    }
    const VkDescriptorSet set = allocateDescriptorSet(pipeline->setLayout.get(), &error);
    if (set == VK_NULL_HANDLE)
    {
        qCWarning(lcVkDevice).noquote() << "draw：" << error;
        return;
    }

    VkDescriptorBufferInfo bufferInfo{uniformBuffer, uniformOffset,
                                      static_cast<VkDeviceSize>(pipeline->uniformBlockBytes)};
    std::array<VkDescriptorImageInfo, rhi::kMaxTextureSlots> imageInfos{};
    std::array<VkWriteDescriptorSet, rhi::kMaxTextureSlots + 1> writes{};
    quint32 writeCount = 0;
    if (pipeline->uniformBlockBytes > 0)
    {
        VkWriteDescriptorSet& write = writes[writeCount++];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &bufferInfo;
    }
    for (qsizetype slot = 0; slot < textures.size(); ++slot)
    {
        const TextureObject& texture = *textures.at(slot);
        VkDescriptorImageInfo& image = imageInfos[static_cast<size_t>(slot)];
        image.sampler = texture.sampler;
        image.imageView = texture.view;
        image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet& write = writes[writeCount++];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = static_cast<quint32>(slot + 1);
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image;
    }
    const VolkDeviceTable& vk = m_context->vk();
    if (writeCount > 0)
    {
        vk.vkUpdateDescriptorSets(m_context->device(), writeCount, writes.data(), 0, nullptr);
    }
    // 网格缓冲在录制绑定命令之前解析并校验：校验失败直接返回时，命令缓冲里还没有任何引用，
    // 不会出现「已录制 bind、却漏登记本帧强引用」的状态
    QSharedPointer<BufferObject> vertices;
    QSharedPointer<BufferObject> indices;
    // 粒子绘制：顶点缓冲有效、索引数为 0，按顶点缓冲直接画（每 6 个顶点一个四边形）
    const bool particleDraw = call.vertexBuffer.isValid() && call.indexCount == 0;
    if (call.vertexBuffer.isValid())
    {
        vertices = m_buffers.value(call.vertexBuffer.id);
        if (vertices.isNull() || vertices->kind != rhi::BufferKind::Vertex)
        {
            qCWarning(lcVkDevice) << "draw：顶点缓冲无效或用途不符，跳过" << call.vertexBuffer.id;
            return;
        }
        if (particleDraw)
        {
            // robustBufferAccess 没有开启：顶点数必须真的落在顶点缓冲里
            if (static_cast<VkDeviceSize>(call.vertexCount) * rhi::kParticleVertexBytes >
                vertices->buffer.size())
            {
                qCWarning(lcVkDevice) << "draw：粒子顶点数超出顶点缓冲" << call.vertexCount
                                      << vertices->buffer.size();
                return;
            }
        }
        else
        {
            indices = m_buffers.value(call.indexBuffer.id);
            if (indices.isNull() || indices->kind != rhi::BufferKind::Index)
            {
                qCWarning(lcVkDevice)
                    << "draw：索引缓冲无效或用途不符，跳过" << call.indexBuffer.id;
                return;
            }
            // 索引数必须真的落在索引缓冲里，越界读取是未定义行为
            if (static_cast<VkDeviceSize>(call.indexCount) * sizeof(quint16) >
                indices->buffer.size())
            {
                qCWarning(lcVkDevice)
                    << "draw：索引数超出索引缓冲" << call.indexCount << indices->buffer.size();
                return;
            }
        }
    }
    vk.vkCmdBindPipeline(m_frameCmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline.get());
    vk.vkCmdBindDescriptorSets(m_frameCmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout.get(),
                               0, 1, &set, 0, nullptr);
    if (!vertices.isNull() && particleDraw)
    {
        // 粒子绘制：只绑顶点缓冲，按顶点数直接画；缓冲引用记进本帧，提交结束后才允许释放
        VkBuffer verticesBuffer = vertices->buffer.buffer();
        const VkDeviceSize vertexOffset = 0;
        vk.vkCmdBindVertexBuffers(m_frameCmd, 0, 1, &verticesBuffer, &vertexOffset);
        vk.vkCmdDraw(m_frameCmd, static_cast<quint32>(call.vertexCount), 1, 0, 0);
        m_frameBuffers.append(vertices);
    }
    else if (!vertices.isNull())
    {
        // 网格绘制：绑定顶点 / 索引缓冲后按索引画
        VkBuffer verticesBuffer = vertices->buffer.buffer();
        const VkBuffer indicesBuffer = indices->buffer.buffer();
        const VkDeviceSize vertexOffset = 0;
        vk.vkCmdBindVertexBuffers(m_frameCmd, 0, 1, &verticesBuffer, &vertexOffset);
        vk.vkCmdBindIndexBuffer(m_frameCmd, indicesBuffer, 0, VK_INDEX_TYPE_UINT16);
        vk.vkCmdDrawIndexed(m_frameCmd, static_cast<quint32>(call.indexCount), 1, 0, 0, 0);
        m_frameBuffers.append(vertices);
        m_frameBuffers.append(indices);
    }
    else
    {
        vk.vkCmdDraw(m_frameCmd, static_cast<quint32>(call.vertexCount), 1, 0, 0);
    }

    // 本帧强引用：帧内 destroy() 不会让命令缓冲引用到已释放的对象
    m_framePipelines.append(pipeline);
    for (const QSharedPointer<TextureObject>& texture : std::as_const(textures))
    {
        m_frameTextures.append(texture);
        if (texture->ownerTarget != 0)
        {
            const QSharedPointer<TargetObject> owner = m_targets.value(texture->ownerTarget);
            if (!owner.isNull())
            {
                m_frameTargets.append(owner);
            }
        }
    }
}

void VkRenderDevice::endPass()
{
    if (m_passTarget.isNull())
    {
        return;
    }
    m_context->vk().vkCmdEndRenderPass(m_frameCmd);
    m_passTarget.reset();
    m_passTargetId = 0;
}

bool VkRenderDevice::readback(rhi::TargetHandle target, QImage* out, QString* error)
{
    // 参数错误（输出为空、还有 pass 未结束、目标无效）只报错、不改录制状态：调用方可以
    // endPass() 之后重试，录制里已有的 pass 仍然有效。
    if (out == nullptr)
    {
        setError(error, QStringLiteral("readback 输出为空"));
        return false;
    }
    if (!m_passTarget.isNull())
    {
        setError(error, QStringLiteral("readback 前必须先 endPass"));
        return false;
    }
    const QSharedPointer<TargetObject> object = m_targets.value(target.id);
    if (object.isNull())
    {
        setError(error, QStringLiteral("readback 的渲染目标无效"));
        return false;
    }
    if (object->image.image() == VK_NULL_HANDLE)
    {
        // 导入目标由 D3D11 侧读回（keyed mutex + CopyResource），Vulkan 端不做回读
        setError(error, QStringLiteral("导入的共享纹理目标不支持回读"));
        return false;
    }
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(object->size.width()) *
                               static_cast<VkDeviceSize>(object->size.height()) * 4U;
    if (object->readback.buffer() == VK_NULL_HANDLE)
    {
        std::optional<AllocatedBuffer> buffer =
            createHostBuffer(*m_context, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, error);
        if (!buffer.has_value())
        {
            // 本帧已经录了 pass 却拿不到回读缓冲：这一帧无法交付，丢弃录制，
            // 否则下一次 beginPass 会接在半截命令缓冲后面，把两帧混在一起提交
            discardFrame();
            return false;
        }
        object->readback = std::move(*buffer);
    }
    if (!ensureRecording(error))
    {
        return false;
    }

    const VolkDeviceTable& vk = m_context->vk();
    LayoutTransition toTransfer;
    toTransfer.image = object->image.image();
    toTransfer.from = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toTransfer.to = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    toTransfer.srcAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    toTransfer.dstAccess = VK_ACCESS_TRANSFER_READ_BIT;
    // 同一帧里这个目标可能已经被顶点 / 片元着色器采样过（乒乓 pass 输出留到主 pass 再用），
    // 那些读也必须先完成，否则回读的写会与之前的采样竞争
    toTransfer.srcStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                          VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    toTransfer.dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    recordTransition(vk, m_frameCmd, toTransfer);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {static_cast<quint32>(object->size.width()),
                          static_cast<quint32>(object->size.height()), 1};
    vk.vkCmdCopyImageToBuffer(m_frameCmd, object->image.image(),
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, object->readback.buffer(), 1,
                              &region);

    LayoutTransition toRead;
    toRead.image = object->image.image();
    toRead.from = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    toRead.to = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toRead.srcAccess = VK_ACCESS_TRANSFER_READ_BIT;
    toRead.dstAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    toRead.srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    // 采样器绑定声明为「顶点 + 片元」两个阶段（见 createSetLayout），因此转回可采样布局后
    // 必须同时对接顶点与片元的读，不能只写片元阶段
    toRead.dstStage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    recordTransition(vk, m_frameCmd, toRead);

    // 复制结果对主机读可见
    VkMemoryBarrier hostBarrier{};
    hostBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vk.vkCmdPipelineBarrier(m_frameCmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                            0, 1, &hostBarrier, 0, nullptr, 0, nullptr);

    m_frameTargets.append(object);
    m_recording = false;
    const bool ended = checkResult(vk.vkEndCommandBuffer(m_frameCmd), "vkEndCommandBuffer", error);
    const bool submitted = ended && m_context->submitAndWait(m_frameCmd, error);
    resetFrame();
    if (!submitted)
    {
        return false;
    }

    vmaInvalidateAllocation(m_context->allocator(), object->readback.allocation(), 0, bytes);
    QImage image(object->size, QImage::Format_RGBA8888_Premultiplied);
    if (image.isNull())
    {
        setError(error, QStringLiteral("回读图像分配失败"));
        return false;
    }
    const auto* source = static_cast<const uchar*>(object->readback.mapped());
    const qsizetype rowBytes = static_cast<qsizetype>(object->size.width()) * 4;
    for (qint32 row = 0; row < object->size.height(); ++row)
    {
        std::memcpy(image.scanLine(row), source + static_cast<qsizetype>(row) * rowBytes,
                    static_cast<size_t>(rowBytes));
    }
    *out = std::move(image);
    return true;
}

}  // namespace my_dock::wallpaper::vulkan
