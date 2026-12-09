/**
 * @file   VkPipelineBuilder.hpp
 * @brief  由规范化着色器程序与固定功能状态构建 Vulkan 图形管线（含描述符集布局与管线布局）。
 *
 * @details
 * 描述符集布局与 `ShaderProgram` 的绑定约定一致：binding 0 为 uniform 块（块大小为 0 时省略），
 * binding 1..textureSlotCount 为组合采样器。四边形管线不带顶点输入（顶点由 `gl_VertexIndex`
 * 生成）；desc.meshInput 为 true 时读 `kSkinnedVertexBytes` 布局的顶点缓冲，
 * 视口与裁剪矩形为动态状态。
 *
 * @note 内部头：只允许 `scene/vulkan/` 下的 .cpp 包含。
 */
#pragma once

#include <QSharedPointer>
#include <QString>
#include <QtGlobal>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/common/render/vulkan/VkContext.hpp"
#include "wallpaper/common/render/vulkan/VkHandles.hpp"

namespace my_dock::wallpaper::vulkan
{
/**
 * @brief 一条编译好的图形管线。
 */
struct PipelineObject
{
    DeviceObject<VkDescriptorSetLayout> setLayout;  ///< 描述符集布局
    DeviceObject<VkPipelineLayout> layout;          ///< 管线布局
    DeviceObject<VkPipeline> pipeline;              ///< 管线
    qint32 uniformBlockBytes{0};                    ///< uniform 块字节数
    qint32 textureSlotCount{0};                     ///< 纹理槽数
};

/**
 * @brief 编译着色器并创建管线。
 * @param context 上下文。
 * @param desc 固定功能状态（混合模式）。
 * @param program 已校验的着色器程序。
 * @param renderPass 兼容的 render pass。
 * @param error 失败原因（含着色器编译日志），可为 nullptr。
 * @return 管线对象；失败返回空指针。
 */
QSharedPointer<PipelineObject> buildPipeline(VkContext& context, const rhi::PipelineDesc& desc,
                                             const rhi::ShaderProgram& program,
                                             VkRenderPass renderPass, QString* error);
}  // namespace my_dock::wallpaper::vulkan
