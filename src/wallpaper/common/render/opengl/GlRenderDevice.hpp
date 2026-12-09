/**
 * @file   GlRenderDevice.hpp
 * @brief  OpenGL 后端的创建入口：不支持 OpenGL 渲染，恒返回空设备并写明原因。
 *
 * @details 工厂经本函数取 OpenGL 设备，`Auto` 偏好据此判定 OpenGL 不可用。
 *
 * @note 内部头：只允许 `rhi/RenderDeviceFactory.cpp` 包含。
 */
#pragma once

#include <QString>
#include <memory>

#include "wallpaper/common/render/rhi/RenderDevice.hpp"

namespace my_dock::wallpaper::opengl
{
/**
 * @brief 创建 OpenGL 渲染设备。
 * @param error 失败原因，可为 nullptr；恒写「OpenGL 后端未实现」。
 * @return 恒为空指针。
 */
std::unique_ptr<rhi::RenderDevice> createGlRenderDevice(QString* error);
}  // namespace my_dock::wallpaper::opengl
