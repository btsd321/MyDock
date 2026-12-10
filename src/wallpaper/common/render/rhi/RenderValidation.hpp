/**
 * @file   RenderValidation.hpp
 * @brief  与后端无关的资源参数校验：纹理描述与数据、渲染目标尺寸、着色器程序与绘制调用。
 *
 * @details
 * 场景内容来自创意工坊，不可信。各后端在分配任何显存之前先调用这里的校验函数，
 * 保证尺寸、mip 级数、每级字节数、uniform 大小都在 `RenderTypes.hpp` 的上限之内，
 * 两个后端对同一份非法输入给出相同的拒绝结果。
 *
 * @note 纯 CPU 逻辑，只依赖 rhi 值类型。
 */
#pragma once

#include <QSize>
#include <QString>
#include <QtGlobal>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"

namespace my_dock::wallpaper::rhi
{
/**
 * @brief 判断格式是否是 4×4 块压缩格式。
 * @param format 像素格式。
 * @return BC1 / BC2 / BC3 返回 true。
 */
bool isBlockCompressed(PixelFormat format);

/**
 * @brief 计算某个尺寸的一级 mip 在该格式下紧密排列的字节数。
 * @param format 像素格式。
 * @param size 该级 mip 的像素尺寸（非空）。
 * @return 字节数；块压缩格式按向上取整的块数计算。
 */
qint64 mipByteSize(PixelFormat format, QSize size);

/**
 * @brief 第 level 级 mip 的尺寸（每级减半，至少 1）。
 * @param base 第 0 级尺寸。
 * @param level mip 级别。
 * @return 该级尺寸。
 */
QSize mipSize(QSize base, qint32 level);

/**
 * @brief 某尺寸允许的最多 mip 级数（减半到 1×1 为止）。
 * @param size 第 0 级尺寸。
 * @return 级数，至少 1。
 */
qint32 maxMipLevels(QSize size);

/**
 * @brief 校验纹理描述与数据。
 * @param desc 纹理描述。
 * @param data 每级 mip 的数据。
 * @param error 失败原因，可为 nullptr。
 * @return 合法返回 true；尺寸为空或超过 `kMaxTextureEdge`、mip 级数越界、
 *         数据级数或每级字节数不符、对非 Rgba8 格式请求生成 mip 时返回 false。
 * @note 请求生成 mip（`desc.generateMipmaps`）时只接受第 0 级数据，其余级由后端生成。
 */
bool validateTexture(const TextureDesc& desc, const TextureData& data, QString* error);

/**
 * @brief 校验渲染目标参数。
 * @param size 像素尺寸。
 * @param format 像素格式。
 * @param error 失败原因，可为 nullptr。
 * @return 尺寸在 1..kMaxTextureEdge 且格式为 Rgba8 / Bgra8 时返回 true。
 * @note Bgra8 只用于导入的共享纹理目标；`RenderDevice::createRenderTarget()`
 *       自己分配的目标只支持 Rgba8。
 */
bool validateRenderTarget(QSize size, PixelFormat format, QString* error);

/**
 * @brief 校验着色器程序的反射信息。
 * @param program 着色器程序。
 * @param error 失败原因，可为 nullptr。
 * @return 源码非空、uniform 块大小在 0..kMaxUniformBytes 且成员不越出块、
 *         纹理槽数在 0..kMaxTextureSlots 时返回 true。
 */
bool validateProgram(const ShaderProgram& program, QString* error);

/**
 * @brief 校验一次绘制的参数是否与管线匹配。
 * @param call 绘制参数。
 * @param uniformBlockBytes 管线的 uniform 块字节数。
 * @param error 失败原因，可为 nullptr。
 * @return 四边形绘制：uniform 数据长度等于块大小、顶点数在 1..6；粒子绘制（`vertexBuffer` 有效且
 *         `indexCount == 0`）：顶点数 ≥6、是 6 的倍数且不超过粒子上限；网格绘制（`vertexBuffer`
 *         有效）：`indexBuffer` 有效、索引数在 3..kMaxDrawIndices 且是 3 的倍数。
 */
bool validateDrawCall(const DrawCall& call, qint32 uniformBlockBytes, QString* error);
}  // namespace my_dock::wallpaper::rhi