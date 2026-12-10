/**
 * @file   VkPipelineBuilder.cpp
 * @brief  VkPipelineBuilder 实现：GLSL → SPIR-V → 着色器模块、描述符集布局、混合状态与图形管线。
 *
 * @note 渲染目标内容按预乘 alpha 存放；各混合模式的系数都以此为前提（见 `blendState()`）。
 */
#include <QList>
#include <array>

#include "wallpaper/common/render/vulkan/VkPipelineBuilder.hpp"
#include "wallpaper/common/render/vulkan/VkShaderCompiler.hpp"

namespace my_dock::wallpaper::vulkan
{
namespace
{
/**
 * @brief 管线构建的中间件。
 */
struct PipelineParts
{
    VkShaderModule vertex{VK_NULL_HANDLE};         ///< 顶点着色器模块
    VkShaderModule fragment{VK_NULL_HANDLE};       ///< 片元着色器模块
    VkPipelineLayout layout{VK_NULL_HANDLE};       ///< 管线布局
    VkRenderPass renderPass{VK_NULL_HANDLE};       ///< 兼容的 render pass
    rhi::BlendMode blend{rhi::BlendMode::Normal};  ///< 混合模式
    bool meshInput{false};                         ///< 是否读取顶点缓冲（网格绘制）
    bool particleInput{false};                     ///< 是否读取粒子顶点缓冲（位置 / uv / 颜色）
};

/**
 * @brief 编译一个阶段并创建着色器模块。
 * @param context 上下文。
 * @param stage 阶段。
 * @param source GLSL 源码。
 * @param name 缓存键（错误信息用）。
 * @param error 失败原因，可为 nullptr。
 * @return 模块；失败时 `get()` 为 VK_NULL_HANDLE。
 */
DeviceObject<VkShaderModule> createModule(VkContext& context, ShaderStage stage,
                                          const QByteArray& source, const QString& name,
                                          QString* error)
{
    const std::optional<QList<quint32>> words = compileGlslToSpirv(stage, source, name, error);
    if (!words.has_value())
    {
        return {};
    }
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = static_cast<size_t>(words->size()) * sizeof(quint32);
    info.pCode = words->constData();
    VkShaderModule module = VK_NULL_HANDLE;
    if (!checkResult(context.vk().vkCreateShaderModule(context.device(), &info, nullptr, &module),
                     "vkCreateShaderModule", error))
    {
        return {};
    }
    return DeviceObject<VkShaderModule>(context.device(), context.vk().vkDestroyShaderModule,
                                        module);
}

/**
 * @brief 按程序的绑定约定创建描述符集布局。
 * @param context 上下文。
 * @param program 着色器程序。
 * @param error 失败原因，可为 nullptr。
 * @return 布局；失败时 `get()` 为 VK_NULL_HANDLE。
 */
DeviceObject<VkDescriptorSetLayout> createSetLayout(VkContext& context,
                                                    const rhi::ShaderProgram& program,
                                                    QString* error)
{
    constexpr VkShaderStageFlags kStages =
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    QList<VkDescriptorSetLayoutBinding> bindings;
    if (program.uniformBlockBytes > 0)
    {
        bindings.append({0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, kStages, nullptr});
    }
    for (qint32 slot = 0; slot < program.textureSlotCount; ++slot)
    {
        bindings.append({static_cast<quint32>(slot + 1), VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                         1, kStages, nullptr});
    }
    VkDescriptorSetLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = static_cast<quint32>(bindings.size());
    info.pBindings = bindings.constData();
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    if (!checkResult(
            context.vk().vkCreateDescriptorSetLayout(context.device(), &info, nullptr, &layout),
            "vkCreateDescriptorSetLayout", error))
    {
        return {};
    }
    return DeviceObject<VkDescriptorSetLayout>(context.device(),
                                               context.vk().vkDestroyDescriptorSetLayout, layout);
}

/**
 * @brief 混合模式对应的颜色附件混合状态（目标为预乘 alpha）。
 * @param mode 混合模式。
 * @return 混合状态：
 *         - Opaque：不混合；
 *         - Normal：着色器输出预乘颜色，`src + dst × (1 - srcA)`；
 *         - Translucent：着色器输出非预乘颜色，颜色 `src × srcA + dst × (1 - srcA)`，
 *           alpha `srcA + dstA × (1 - srcA)`，结果仍是预乘；
 *         - Additive：颜色 `src × srcA + dst`，目标 alpha 不变。
 * @note 不写 `default` 分支：给 `rhi::BlendMode` 加枚举值时 `-Wswitch` / C4062 会直接报错，
 *       不会静默按 Normal 处理。枚举值越界（实际不会发生）时保持默认的不混合。
 */
VkPipelineColorBlendAttachmentState blendState(rhi::BlendMode mode)
{
    VkPipelineColorBlendAttachmentState state{};
    state.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    state.colorBlendOp = VK_BLEND_OP_ADD;
    state.alphaBlendOp = VK_BLEND_OP_ADD;
    switch (mode)
    {
        case rhi::BlendMode::Opaque:
            state.blendEnable = VK_FALSE;
            break;
        case rhi::BlendMode::Translucent:
            state.blendEnable = VK_TRUE;
            state.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            state.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            state.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case rhi::BlendMode::Additive:
            state.blendEnable = VK_TRUE;
            state.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            state.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            state.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            break;
        case rhi::BlendMode::Normal:
            state.blendEnable = VK_TRUE;
            state.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            state.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            state.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            break;
    }
    return state;
}

/**
 * @brief 创建图形管线。
 * @param context 上下文。
 * @param parts 着色器模块、布局、render pass、混合模式与顶点输入布局选择（meshInput /
 * particleInput）。
 * @param error 失败原因，可为 nullptr。
 * @return 管线；失败时 `get()` 为 VK_NULL_HANDLE。
 */
DeviceObject<VkPipeline> createGraphicsPipeline(VkContext& context, const PipelineParts& parts,
                                                QString* error)
{
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = parts.vertex;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = parts.fragment;
    stages[1].pName = "main";

    // 网格绘制（puppet）读顶点缓冲：位置 vec2 / 贴图坐标 vec2 / 四骨骼下标 uvec4 / 四骨骼权重
    // vec4， 共 48 字节；四边形绘制没有顶点输入，顶点由着色器按 gl_VertexIndex 生成
    const std::array<VkVertexInputBindingDescription, 1> binding{{VkVertexInputBindingDescription{
        0, static_cast<quint32>(rhi::kSkinnedVertexBytes), VK_VERTEX_INPUT_RATE_VERTEX}}};
    const std::array<VkVertexInputAttributeDescription, 4> attributes{
        {VkVertexInputAttributeDescription{0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
         VkVertexInputAttributeDescription{1, 0, VK_FORMAT_R32G32_SFLOAT, 8},
         VkVertexInputAttributeDescription{2, 0, VK_FORMAT_R32G32B32A32_UINT, 16},
         VkVertexInputAttributeDescription{3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32}}};
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    // 粒子绘制读 32 字节顶点：位置 vec2 / 贴图坐标 vec2 / 顶点色 vec4
    const std::array<VkVertexInputBindingDescription, 1> particleBinding{
        {VkVertexInputBindingDescription{0, static_cast<quint32>(rhi::kParticleVertexBytes),
                                         VK_VERTEX_INPUT_RATE_VERTEX}}};
    const std::array<VkVertexInputAttributeDescription, 3> particleAttributes{
        {VkVertexInputAttributeDescription{0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
         VkVertexInputAttributeDescription{1, 0, VK_FORMAT_R32G32_SFLOAT, 8},
         VkVertexInputAttributeDescription{2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16}}};
    if (parts.meshInput)
    {
        vertexInput.vertexBindingDescriptionCount = static_cast<quint32>(binding.size());
        vertexInput.pVertexBindingDescriptions = binding.data();
        vertexInput.vertexAttributeDescriptionCount = static_cast<quint32>(attributes.size());
        vertexInput.pVertexAttributeDescriptions = attributes.data();
    }
    else if (parts.particleInput)
    {
        vertexInput.vertexBindingDescriptionCount = static_cast<quint32>(particleBinding.size());
        vertexInput.pVertexBindingDescriptions = particleBinding.data();
        vertexInput.vertexAttributeDescriptionCount =
            static_cast<quint32>(particleAttributes.size());
        vertexInput.pVertexAttributeDescriptions = particleAttributes.data();
    }
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0F;
    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    const VkPipelineColorBlendAttachmentState attachment = blendState(parts.blend);
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const std::array<VkDynamicState, 2> dynamicStates{VK_DYNAMIC_STATE_VIEWPORT,
                                                      VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = static_cast<quint32>(dynamicStates.size());
    dynamic.pDynamicStates = dynamicStates.data();

    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = static_cast<quint32>(stages.size());
    info.pStages = stages.data();
    info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = parts.layout;
    info.renderPass = parts.renderPass;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (!checkResult(context.vk().vkCreateGraphicsPipelines(context.device(), VK_NULL_HANDLE, 1,
                                                            &info, nullptr, &pipeline),
                     "vkCreateGraphicsPipelines", error))
    {
        return {};
    }
    return DeviceObject<VkPipeline>(context.device(), context.vk().vkDestroyPipeline, pipeline);
}
}  // namespace

/**
 * @brief 编译两个阶段并创建完整图形管线（着色器模块 + 描述符集布局 + 管线布局 + 管线）。
 * @param context 上下文。
 * @param desc 固定功能状态：混合模式、目标格式与顶点输入布局（四边形 / 网格 / 粒子）。
 * @param program 规范化后的着色器程序。
 * @param renderPass 管线使用的 render pass。
 * @param error 失败原因，可为 nullptr。
 * @return 管线对象；任一环节失败返回空指针（已创建的中间对象由 RAII 释放）。
 */
QSharedPointer<PipelineObject> buildPipeline(VkContext& context, const rhi::PipelineDesc& desc,
                                             const rhi::ShaderProgram& program,
                                             VkRenderPass renderPass, QString* error)
{
    const DeviceObject<VkShaderModule> vertex =
        createModule(context, ShaderStage::Vertex, program.vertexGlsl, program.cacheKey, error);
    if (vertex.get() == VK_NULL_HANDLE)
    {
        return {};
    }
    const DeviceObject<VkShaderModule> fragment =
        createModule(context, ShaderStage::Fragment, program.fragmentGlsl, program.cacheKey, error);
    if (fragment.get() == VK_NULL_HANDLE)
    {
        return {};
    }
    auto object = QSharedPointer<PipelineObject>::create();
    object->setLayout = createSetLayout(context, program, error);
    if (object->setLayout.get() == VK_NULL_HANDLE)
    {
        return {};
    }
    const VkDescriptorSetLayout setLayout = object->setLayout.get();
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    if (!checkResult(
            context.vk().vkCreatePipelineLayout(context.device(), &layoutInfo, nullptr, &layout),
            "vkCreatePipelineLayout", error))
    {
        return {};
    }
    object->layout = DeviceObject<VkPipelineLayout>(context.device(),
                                                    context.vk().vkDestroyPipelineLayout, layout);

    PipelineParts parts;
    parts.vertex = vertex.get();
    parts.fragment = fragment.get();
    parts.layout = layout;
    parts.renderPass = renderPass;
    parts.blend = desc.blend;
    parts.meshInput = desc.meshInput;
    parts.particleInput = desc.particleInput;
    object->pipeline = createGraphicsPipeline(context, parts, error);
    if (object->pipeline.get() == VK_NULL_HANDLE)
    {
        return {};
    }
    object->uniformBlockBytes = program.uniformBlockBytes;
    object->textureSlotCount = program.textureSlotCount;
    return object;
}
}  // namespace my_dock::wallpaper::vulkan
