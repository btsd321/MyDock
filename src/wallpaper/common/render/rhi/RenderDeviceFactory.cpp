/**
 * @file   RenderDeviceFactory.cpp
 * @brief  RenderDeviceFactory 实现：按种类分派到各后端的创建入口，`Auto` 依次尝试 Vulkan、OpenGL。
 */
#include <QList>
#include <QLoggingCategory>
#include <QStringList>

#include "wallpaper/common/render/opengl/GlRenderDevice.hpp"
#include "wallpaper/common/render/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/common/render/vulkan/VulkanRenderDevice.hpp"

namespace my_dock::wallpaper::rhi
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcRenderFactory, "mydock.wallpaper.scene")
}  // namespace

RenderDevicePtr createRenderDevice(RenderBackendKind kind, QString* error)
{
    switch (kind)
    {
        case RenderBackendKind::Vulkan:
            return vulkan::createVulkanRenderDevice(error);
        case RenderBackendKind::OpenGL:
            return opengl::createGlRenderDevice(error);
    }
    if (error != nullptr)
    {
        *error = QStringLiteral("未知的渲染后端：%1").arg(static_cast<qint32>(kind));
    }
    return nullptr;
}

RenderDevicePtr createPreferredRenderDevice(RenderBackendPreference preference, QString* error)
{
    QList<RenderBackendKind> order;
    switch (preference)
    {
        case RenderBackendPreference::Vulkan:
            order = {RenderBackendKind::Vulkan};
            break;
        case RenderBackendPreference::OpenGL:
            order = {RenderBackendKind::OpenGL};
            break;
        case RenderBackendPreference::Auto:
        default:
            order = {RenderBackendKind::Vulkan, RenderBackendKind::OpenGL};
            break;
    }
    QStringList failures;
    for (const RenderBackendKind kind : std::as_const(order))
    {
        QString reason;
        RenderDevicePtr device = createRenderDevice(kind, &reason);
        if (device)
        {
            qCInfo(lcRenderFactory).noquote() << "渲染设备：" << device->description();
            return device;
        }
        const QString line = renderBackendKindKey(kind) + QStringLiteral("：") + reason;
        qCInfo(lcRenderFactory).noquote() << "渲染后端不可用" << line;
        failures.append(line);
    }
    if (error != nullptr)
    {
        *error = failures.join(QLatin1Char('\n'));
    }
    return nullptr;
}
}  // namespace my_dock::wallpaper::rhi
