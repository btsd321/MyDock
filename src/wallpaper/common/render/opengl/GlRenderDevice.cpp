/**
 * @file   GlRenderDevice.cpp
 * @brief  GlRenderDevice 实现：不支持 OpenGL 渲染，返回空设备。
 */
#include "wallpaper/common/render/opengl/GlRenderDevice.hpp"

namespace my_dock::wallpaper::opengl
{
std::unique_ptr<rhi::RenderDevice> createGlRenderDevice(QString* error)
{
    if (error != nullptr)
    {
        *error = QStringLiteral("OpenGL 后端未实现");
    }
    return nullptr;
}
}  // namespace my_dock::wallpaper::opengl
