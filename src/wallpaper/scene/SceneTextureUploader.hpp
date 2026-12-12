/**
 * @file   SceneTextureUploader.hpp
 * @brief  把图像字节转换成可绘制的 GPU 纹理：原始 mip、块压缩与 FreeImage 封装三条路径。
 *
 * @details
 * 只负责「字节 → 纹理」这一步：解码、尺寸与字节预算校验、像素格式选择、mip 生成都收在这里。
 * 三个入口的分工是：`upload()` 是通用原语（给定描述与 mip 数据直接上传），`uploadEncoded()`
 * 解 FreeImage 封装的图像（PNG / JPEG 等），`uploadRaw()` 处理 `.tex` 的原始 mip 链——设备支持
 * 该块压缩格式时原样上传，否则展开成 RGBA8。
 *
 * 它不持有缓存——同一路径只上传一次的去重由 `SceneRenderer::Impl` 负责，本类每次调用都产出
 * 新的纹理句柄。
 */
#pragma once

#include <QByteArray>
#include <QList>
#include <QSize>
#include <QString>

#include "wallpaper/common/render/rhi/RenderDevice.hpp"
#include "wallpaper/common/render/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/format/TexFile.hpp"
#include "wallpaper/scene/detail/SceneRendererTypes.hpp"

namespace my_dock::wallpaper::scene
{
/**
 * @brief 纹理上传器：把原始 mip 数据、块压缩数据与 FreeImage 封装图像变成 GPU 纹理。
 */
class SceneTextureUploader
{
public:
    /**
     * @brief 构造。
     * @param device 渲染设备的持有指针（非拥有）；渲染器在 `open()` 里才创建设备，因此这里
     *        持有指针的引用而不是快照，创建之后的上传会自然看到新设备。
     */
    explicit SceneTextureUploader(const rhi::RenderDevicePtr& device);

    /**
     * @brief 上传一张 RGBA8 / 块压缩图像。
     * @param desc 纹理描述。
     * @param data mip 数据。
     * @param imageSize 有效图像尺寸。
     * @param options 寻址与过滤方式。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果；失败时 `texture` 无效。
     */
    detail::UploadedImage upload(rhi::TextureDesc desc, const rhi::TextureData& data,
                                 QSize imageSize, const detail::TextureOptions& options,
                                 QString* error);

    /**
     * @brief 解码 FreeImage 封装的图像并上传（后端生成 mip）。
     * @param encoded PNG / JPEG 等字节。
     * @param options 寻址与过滤方式。
     * @param sizeLimit 解码尺寸上限（像素，按比例缩小后解码）；空表示不限制。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    detail::UploadedImage uploadEncoded(const QByteArray& encoded,
                                        const detail::TextureOptions& options, QSize sizeLimit,
                                        QString* error);

    /**
     * @brief 把一张原始 mip 图像转换成可上传的格式并上传。
     * @param tex 纹理文件（取格式与图像尺寸）。
     * @param mips 该图像的 mip 列表。
     * @param options 寻址、过滤与双通道展开方式。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    detail::UploadedImage uploadRaw(const format::TexFile& tex,
                                    const QList<format::TexMip>& mips,
                                    const detail::TextureOptions& options, QString* error);

private:
    const rhi::RenderDevicePtr& m_device;  ///< 渲染设备的持有指针（非拥有，随渲染器更新）
};
}  // namespace my_dock::wallpaper::scene
