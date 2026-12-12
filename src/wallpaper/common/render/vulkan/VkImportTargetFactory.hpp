/**
 * @file   VkImportTargetFactory.hpp
 * @brief  把 D3D11 共享纹理（NT 句柄）导入成 Vulkan 渲染目标。
 *
 * @details
 * Win32 外部内存这条路要走一串 Vulkan 调用：带外部内存标志建 image、从物理设备挑内存类型、
 * 导入并绑定 D3D11 纹理的内存、把初始布局转到可采样、再建视图与帧缓冲。这段逻辑与设备其余
 * 部分没有共享状态，只依赖上下文与一个 render pass，因此单独成类。
 *
 * 本类不登记目标：创建成功的目标对象交回调用方，由它分配 id 并放进自己的目标表。
 */
#pragma once

#include <QSharedPointer>
#include <QSize>
#include <QString>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/common/render/vulkan/VkContext.hpp"

namespace my_dock::wallpaper::vulkan
{
struct TargetObject;

/**
 * @brief 导入目标工厂：一次调用产出一个可绘制的导入目标。
 */
class VkImportTargetFactory
{
public:
    /**
     * @brief 一次导入的请求。
     */
    struct Request
    {
        QSize size;                                        ///< 像素尺寸
        rhi::PixelFormat format{rhi::PixelFormat::Bgra8};  ///< 像素格式，只支持 Bgra8
        void* sharedHandle{nullptr};                       ///< 共享纹理 NT 句柄（调用方持有）
        VkRenderPass clearPass{VK_NULL_HANDLE};  ///< 载入方式为 CLEAR 的 Bgra8 render pass
        QString* error{nullptr};                 ///< 失败原因输出，可为 nullptr
    };

    /**
     * @brief 构造。
     * @param context Vulkan 上下文（非拥有）；设备未启用外部内存时创建会失败。
     */
    explicit VkImportTargetFactory(VkContext& context);

    /**
     * @brief 按请求导入一个渲染目标。
     * @param request 导入参数。
     * @return 目标对象；失败返回空，原因写进 `request.error`。由调用方分配 id 并登记。
     */
    QSharedPointer<TargetObject> create(const Request& request) const;

private:
    /**
     * @brief 建 image 用的参数。
     */
    struct ImageSpec
    {
        QSize size;                            ///< 像素尺寸
        VkFormat format{VK_FORMAT_UNDEFINED};  ///< 已转换的 Vulkan 格式
    };

    /**
     * @brief 建视图与帧缓冲用的参数。
     */
    struct ViewSpec
    {
        VkImage image{VK_NULL_HANDLE};           ///< 目标 image
        ImageSpec target;                        ///< 尺寸与格式
        VkRenderPass clearPass{VK_NULL_HANDLE};  ///< CLEAR 载入方式的 render pass
    };

    /**
     * @brief 校验请求的前置条件。
     * @param request 导入参数。
     * @return 可以继续导入返回 true。
     */
    bool validate(const Request& request) const;

    /**
     * @brief 创建带外部内存标志的 image（尚未绑定内存）。
     * @param spec image 的尺寸与格式。
     * @param out 输出的 image；失败时为 VK_NULL_HANDLE。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool createExternalImage(const ImageSpec& spec, VkImage* out, QString* error) const;

    /**
     * @brief 从物理设备的内存类型里挑一个可用的：优先 DEVICE_LOCAL。
     * @param requirements image 的内存需求。
     * @return 内存类型下标；没有精确匹配时退回第一个允许的类型。
     */
    quint32 pickMemoryType(const VkMemoryRequirements& requirements) const;

    /**
     * @brief 导入并绑定共享纹理的内存，随后把 image 转到可采样的初始布局。
     * @param request 导入参数（取共享句柄与错误输出）。
     * @param image 目标 image。
     * @param out 输出的设备内存；失败时为 VK_NULL_HANDLE。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；失败时本函数已释放自己申请的内存，`image` 由调用方销毁。
     */
    bool importSharedMemory(const Request& request, VkImage image, VkDeviceMemory* out,
                            QString* error) const;

    /**
     * @brief 把导入的 image 从 UNDEFINED 转到 SHADER_READ_ONLY_OPTIMAL。
     * @param image 目标 image。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool transitionToSampled(VkImage image, QString* error) const;

    /**
     * @brief 为导入的 image 建立视图与帧缓冲。
     * @param spec 目标 image、尺寸格式与 render pass。
     * @param outView 输出的 image view。
     * @param outFramebuffer 输出的帧缓冲。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；失败时本函数已释放自己创建的对象。
     */
    bool createViewAndFramebuffer(const ViewSpec& spec, VkImageView* outView,
                                  VkFramebuffer* outFramebuffer, QString* error) const;

    VkContext& m_context;  ///< Vulkan 上下文（非拥有）
};
}  // namespace my_dock::wallpaper::vulkan
