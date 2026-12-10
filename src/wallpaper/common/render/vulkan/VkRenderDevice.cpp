/**
 * @file   VkRenderDevice.cpp
 * @brief  VkRenderDevice 实现：资源表、管线缓存、帧命令录制、uniform / 描述符分配、回读与
 *         无回读提交（直出共享纹理）。
 *
 * @note 资源创建（纹理上传、目标初始化）各自同步提交；一帧的 pass 录进常驻命令缓冲，
 *       在 `readback()`（回读）或 `flush()`（直出）时一次提交并等待。没有跨帧在途的 GPU 工作，
 *       因此帧外的 `destroy()` 可以立即释放对象。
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

namespace my_dock::wallpaper::vulkan
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcVkDevice, "mydock.wallpaper.scene.vulkan")

/// 单块 uniform 缓冲的默认字节数。
constexpr VkDeviceSize kUniformChunkBytes = 256 * 1024;

/// 单个描述符池可分配的描述符集数。
constexpr quint32 kSetsPerPool = 256;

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
 * @brief 采样器缓存键。
 * @param address 寻址方式。
 * @param linear 是否线性过滤。
 * @return 键。
 */
qint32 samplerKey(rhi::AddressMode address, bool linear)
{
    return static_cast<qint32>(address) * 2 + (linear ? 1 : 0);
}

/**
 * @brief 写入失败原因。
 * @param error 输出位置，可为 nullptr。
 * @param message 原因。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}
}  // namespace

std::unique_ptr<rhi::RenderDevice> createVulkanRenderDevice(QString* error)
{
    return VkRenderDevice::create(error);
}

std::unique_ptr<VkRenderDevice> VkRenderDevice::create(QString* error)
{
    std::unique_ptr<VkContext> context = VkContext::create(error);
    if (!context)
    {
        return nullptr;
    }
    // 构造函数是私有的，std::make_unique 无法调用；这里立即交给 unique_ptr 接管
    std::unique_ptr<VkRenderDevice> device(new VkRenderDevice(std::move(context)));
    if (!device->initialize(error))
    {
        return nullptr;
    }
    return device;
}

VkRenderDevice::VkRenderDevice(std::unique_ptr<VkContext> context) : m_context(std::move(context))
{
}

VkRenderDevice::~VkRenderDevice()
{
    // 先丢弃可能未完成的录制：录了一半的命令缓冲还引用着帧内的帧缓冲 / 视图 / 管线，
    // 释放这些对象之前必须让它退出录制状态（Vulkan 不允许销毁仍被命令缓冲引用的对象）
    discardFrame();
    // 所有提交都是同步等待的；这里再等一次，保证成员析构时 GPU 不再引用任何对象
    if (m_context && m_context->device() != VK_NULL_HANDLE)
    {
        m_context->vk().vkDeviceWaitIdle(m_context->device());
    }
    m_frameTextures.clear();
    m_frameTargets.clear();
    m_framePipelines.clear();
    m_passTarget.reset();
}

bool VkRenderDevice::initialize(QString* error)
{
    m_clearPass = createRenderPass(*m_context, true, error);
    m_loadPass = createRenderPass(*m_context, false, error);
    // 外部导入目标（D3D11 共享纹理）是 BGRA8：帧缓冲附件格式必须与 render pass 完全一致
    m_clearPassBgra = createRenderPass(*m_context, true, error, VK_FORMAT_B8G8R8A8_UNORM);
    m_loadPassBgra = createRenderPass(*m_context, false, error, VK_FORMAT_B8G8R8A8_UNORM);
    if (m_clearPass.get() == VK_NULL_HANDLE || m_loadPass.get() == VK_NULL_HANDLE ||
        m_clearPassBgra.get() == VK_NULL_HANDLE || m_loadPassBgra.get() == VK_NULL_HANDLE)
    {
        return false;
    }

    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_context->commandPool();
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    if (!checkResult(
            m_context->vk().vkAllocateCommandBuffers(m_context->device(), &allocInfo, &m_frameCmd),
            "vkAllocateCommandBuffers", error))
    {
        return false;
    }

    // 未绑定的纹理槽采样 1×1 不透明白：颜色乘子原样生效，着色器不需要分支
    rhi::TextureDesc desc;
    desc.size = QSize(1, 1);
    rhi::TextureData data;
    data.mips.append(QByteArray(4, static_cast<char>(0xFF)));
    const VkSampler sampler = samplerFor(desc.address, desc.linearFilter, error);
    if (sampler == VK_NULL_HANDLE)
    {
        return false;
    }
    m_defaultTexture = createTextureObject(*m_context, desc, data, sampler, error);
    return !m_defaultTexture.isNull();
}

RenderBackendKind VkRenderDevice::kind() const
{
    return RenderBackendKind::Vulkan;
}

QString VkRenderDevice::description() const
{
    return m_context->description();
}

bool VkRenderDevice::supportsFormat(rhi::PixelFormat format) const
{
    if (format == rhi::PixelFormat::Rgba8)
    {
        return true;
    }
    if (rhi::isBlockCompressed(format) && !m_context->blockCompressionEnabled())
    {
        return false;
    }
    const VkFormatFeatureFlags features = m_context->formatFeatures(toVkFormat(format));
    return (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0U;
}

rhi::TextureHandle VkRenderDevice::createTexture(const rhi::TextureDesc& desc,
                                                 const rhi::TextureData& data, QString* error)
{
    if (!rhi::validateTexture(desc, data, error))
    {
        return {};
    }
    if (!supportsFormat(desc.format))
    {
        setError(error,
                 QStringLiteral("设备不支持该纹理格式：%1").arg(static_cast<qint32>(desc.format)));
        return {};
    }
    const VkSampler sampler = samplerFor(desc.address, desc.linearFilter, error);
    if (sampler == VK_NULL_HANDLE)
    {
        return {};
    }
    QSharedPointer<TextureObject> object =
        createTextureObject(*m_context, desc, data, sampler, error);
    if (object.isNull())
    {
        return {};
    }
    const quint32 id = nextId();
    m_textures.insert(id, object);
    return rhi::TextureHandle{id};
}

rhi::TargetHandle VkRenderDevice::createRenderTarget(QSize size, rhi::PixelFormat format,
                                                     QString* error)
{
    if (!rhi::validateRenderTarget(size, format, error))
    {
        return {};
    }
    if (format != rhi::PixelFormat::Rgba8)
    {
        // 自有目标固定 RGBA8；BGRA8 只用于导入的共享纹理（由 createImportedTarget 处理）
        setError(error, QStringLiteral("自有渲染目标只支持 Rgba8"));
        return {};
    }
    const VkSampler sampler = samplerFor(rhi::AddressMode::Clamp, true, error);
    if (sampler == VK_NULL_HANDLE)
    {
        return {};
    }
    QSharedPointer<TargetObject> target =
        createTargetObject(*m_context, size, m_clearPass.get(), error);
    if (target.isNull())
    {
        return {};
    }
    const quint32 targetId = nextId();
    const quint32 textureId = nextId();
    auto texture = QSharedPointer<TextureObject>::create();
    texture->view = target->view.get();
    texture->sampler = sampler;
    texture->ownerTarget = targetId;
    target->textureId = textureId;
    m_targets.insert(targetId, target);
    m_textures.insert(textureId, texture);
    return rhi::TargetHandle{targetId};
}

rhi::TextureHandle VkRenderDevice::targetTexture(rhi::TargetHandle target) const
{
    const QSharedPointer<TargetObject> object = m_targets.value(target.id);
    if (object.isNull())
    {
        return {};
    }
    return rhi::TextureHandle{object->textureId};
}

rhi::PipelineHandle VkRenderDevice::createPipeline(const rhi::PipelineDesc& desc,
                                                   const rhi::ShaderProgram& program,
                                                   QString* error)
{
    if (!rhi::validateProgram(program, error))
    {
        return {};
    }
    if (desc.targetFormat != rhi::PixelFormat::Rgba8 &&
        desc.targetFormat != rhi::PixelFormat::Bgra8)
    {
        setError(error, QStringLiteral("管线目标格式只支持 Rgba8 / Bgra8"));
        return {};
    }
    // 源码哈希、目标格式与顶点输入状态一并进键：同名程序换了源码、目标格式或顶点布局
    // 都不会误用旧管线
    const QString key = QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8|%9")
                            .arg(program.cacheKey)
                            .arg(qHash(program.vertexGlsl))
                            .arg(qHash(program.fragmentGlsl))
                            .arg(static_cast<qint32>(desc.blend))
                            .arg(static_cast<qint32>(desc.targetFormat))
                            .arg(program.uniformBlockBytes)
                            .arg(program.textureSlotCount)
                            .arg(desc.meshInput ? 1 : 0)
                            .arg(desc.particleInput ? 1 : 0);
    QSharedPointer<PipelineObject> object = m_pipelineCache.value(key).toStrongRef();
    if (object.isNull())
    {
        // 管线绑定 render pass：目标格式不同必须用对应的 pass，否则帧缓冲与管线不兼容
        const VkRenderPass renderPass = desc.targetFormat == rhi::PixelFormat::Bgra8
                                            ? m_clearPassBgra.get()
                                            : m_clearPass.get();
        object = buildPipeline(*m_context, desc, program, renderPass, error);
        if (object.isNull())
        {
            return {};
        }
        m_pipelineCache.insert(key, object.toWeakRef());
    }
    const quint32 id = nextId();
    m_pipelines.insert(id, object);
    return rhi::PipelineHandle{id};
}

void VkRenderDevice::destroy(rhi::TextureHandle handle)
{
    const QSharedPointer<TextureObject> object = m_textures.value(handle.id);
    if (object.isNull() || object->ownerTarget != 0)
    {
        return;
    }
    m_textures.remove(handle.id);
}

void VkRenderDevice::destroy(rhi::TargetHandle handle)
{
    const QSharedPointer<TargetObject> object = m_targets.take(handle.id);
    if (object.isNull())
    {
        return;
    }
    m_textures.remove(object->textureId);
}

void VkRenderDevice::destroy(rhi::PipelineHandle handle)
{
    m_pipelines.remove(handle.id);
    // 缓存里只剩失效弱引用的条目顺带清掉，避免长时间运行后缓存只增不减
    for (auto it = m_pipelineCache.begin(); it != m_pipelineCache.end();)
    {
        it = it.value().isNull() ? m_pipelineCache.erase(it) : std::next(it);
    }
}

rhi::BufferHandle VkRenderDevice::createBuffer(rhi::BufferKind kind, const QByteArray& data,
                                               qint32 strideBytes, QString* error)
{
    if (data.isEmpty())
    {
        setError(error, QStringLiteral("缓冲数据为空"));
        return {};
    }
    if (strideBytes <= 0)
    {
        setError(error, QStringLiteral("缓冲步长非法：%1").arg(strideBytes));
        return {};
    }
    if (kind == rhi::BufferKind::Vertex && data.size() % strideBytes != 0)
    {
        setError(error, QStringLiteral("顶点数据 %1 字节不是 %2 字节步长的整数倍")
                            .arg(data.size())
                            .arg(strideBytes));
        return {};
    }
    if (kind == rhi::BufferKind::Index && (strideBytes != 2 || data.size() % 2 != 0))
    {
        setError(error, QStringLiteral("索引数据 %1 字节不是 2 字节对齐").arg(data.size()));
        return {};
    }
    const VkBufferUsageFlags usage = kind == rhi::BufferKind::Index
                                         ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                                         : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    // 网格数据在打开场景时上传一次、之后只读：主机可见 + 持久映射，省掉 staging 与等待
    std::optional<AllocatedBuffer> buffer =
        createHostBuffer(*m_context, static_cast<VkDeviceSize>(data.size()), usage, false, error);
    if (!buffer.has_value())
    {
        return {};
    }
    std::memcpy(buffer->mapped(), data.constData(), static_cast<size_t>(data.size()));
    // VMA 给的主机可见内存不一定是一致的（coherent）：首次上传后必须 flush，否则顶点着色器
    // 可能读到旧值或写了一半的数据
    if (vmaFlushAllocation(m_context->allocator(), buffer->allocation(), 0, VK_WHOLE_SIZE) !=
        VK_SUCCESS)
    {
        setError(error, QStringLiteral("缓冲上传后 flush 失败"));
        return {};
    }
    auto object = QSharedPointer<BufferObject>::create();
    object->buffer = std::move(*buffer);
    object->kind = kind;
    const quint32 id = nextId();
    m_buffers.insert(id, object);
    return rhi::BufferHandle{id};
}

bool VkRenderDevice::updateBuffer(rhi::BufferHandle handle, const QByteArray& data, QString* error)
{
    const QSharedPointer<BufferObject> object = m_buffers.value(handle.id);
    if (object.isNull())
    {
        setError(error, QStringLiteral("updateBuffer：句柄无效"));
        return false;
    }
    if (data.isEmpty())
    {
        setError(error, QStringLiteral("updateBuffer：数据为空"));
        return false;
    }
    if (static_cast<VkDeviceSize>(data.size()) > object->buffer.size())
    {
        setError(error, QStringLiteral("updateBuffer：数据 %1 字节超过缓冲容量 %2")
                            .arg(data.size())
                            .arg(object->buffer.size()));
        return false;
    }
    std::memcpy(object->buffer.mapped(), data.constData(), static_cast<size_t>(data.size()));
    if (vmaFlushAllocation(m_context->allocator(), object->buffer.allocation(), 0,
                           static_cast<VkDeviceSize>(data.size())) != VK_SUCCESS)
    {
        setError(error, QStringLiteral("updateBuffer：flush 失败"));
        return false;
    }
    return true;
}

void VkRenderDevice::destroy(rhi::BufferHandle handle)
{
    m_buffers.remove(handle.id);
}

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
bool VkRenderDevice::flush(QString* error)
{
    if (!m_recording)
    {
        resetFrame();
        return true;
    }
    if (!m_passTarget.isNull())
    {
        setError(error, QStringLiteral("flush 前必须先 endPass"));
        return false;
    }
    const VolkDeviceTable& vk = m_context->vk();
    m_recording = false;
    const bool ended = checkResult(vk.vkEndCommandBuffer(m_frameCmd), "vkEndCommandBuffer", error);
    const bool submitted = ended && m_context->submitAndWait(m_frameCmd, error);
    resetFrame();
    return submitted;
}

void VkRenderDevice::discardFrame()
{
    if (m_context && m_context->device() != VK_NULL_HANDLE && m_recording)
    {
        const VolkDeviceTable& vk = m_context->vk();
        if (!m_passTarget.isNull())
        {
            // 录制停在 render pass 中间：先结束它，命令缓冲才能安全地重置
            vk.vkCmdEndRenderPass(m_frameCmd);
        }
        // 重置即丢弃整段录制，之后 beginPass() 会从干净的帧命令缓冲重新开始
        vk.vkResetCommandBuffer(m_frameCmd, 0);
    }
    m_passTarget.reset();
    m_passTargetId = 0;
    resetFrame();
}
}  // namespace my_dock::wallpaper::vulkan