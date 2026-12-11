/**
 * @file   VkRenderDevice.cpp
 * @brief  Vulkan 渲染设备：创建与初始化、管线与纹理缓存、缓冲表与帧生命周期。
 *
 * @details
 * 渲染通道（beginPass / draw / endPass / readback）在 `VkRenderDevicePass.cpp`，采样器、
 * uniform 分配、描述符池、纹理解析与帧重置在 `VkRenderDeviceResources.cpp`；两处共用的工具
 * 在 `detail/VkDeviceSupport.hpp`。
 *
 * @note 所有 Vk 调用都经 Volk 的函数表，未加载的设备函数会直接崩溃，因此必须先 `initialize()`。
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
Q_LOGGING_CATEGORY(lcVkDevice, "mydock.wallpaper.scene.vulkan")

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