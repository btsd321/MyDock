/**
 * @file   VkCommon.cpp
 * @brief  VkCommon 实现：结果码文本与失败判定。
 */
#include "wallpaper/common/render/vulkan/VkCommon.hpp"

namespace my_dock::wallpaper::vulkan
{
QString resultText(VkResult result)
{
    switch (result)
    {
        case VK_SUCCESS:
            return QStringLiteral("VK_SUCCESS");
        case VK_NOT_READY:
            return QStringLiteral("VK_NOT_READY");
        case VK_TIMEOUT:
            return QStringLiteral("VK_TIMEOUT");
        case VK_ERROR_OUT_OF_HOST_MEMORY:
            return QStringLiteral("VK_ERROR_OUT_OF_HOST_MEMORY");
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            return QStringLiteral("VK_ERROR_OUT_OF_DEVICE_MEMORY");
        case VK_ERROR_INITIALIZATION_FAILED:
            return QStringLiteral("VK_ERROR_INITIALIZATION_FAILED");
        case VK_ERROR_DEVICE_LOST:
            return QStringLiteral("VK_ERROR_DEVICE_LOST");
        case VK_ERROR_MEMORY_MAP_FAILED:
            return QStringLiteral("VK_ERROR_MEMORY_MAP_FAILED");
        case VK_ERROR_LAYER_NOT_PRESENT:
            return QStringLiteral("VK_ERROR_LAYER_NOT_PRESENT");
        case VK_ERROR_EXTENSION_NOT_PRESENT:
            return QStringLiteral("VK_ERROR_EXTENSION_NOT_PRESENT");
        case VK_ERROR_FEATURE_NOT_PRESENT:
            return QStringLiteral("VK_ERROR_FEATURE_NOT_PRESENT");
        case VK_ERROR_INCOMPATIBLE_DRIVER:
            return QStringLiteral("VK_ERROR_INCOMPATIBLE_DRIVER");
        case VK_ERROR_TOO_MANY_OBJECTS:
            return QStringLiteral("VK_ERROR_TOO_MANY_OBJECTS");
        case VK_ERROR_FORMAT_NOT_SUPPORTED:
            return QStringLiteral("VK_ERROR_FORMAT_NOT_SUPPORTED");
        case VK_ERROR_OUT_OF_POOL_MEMORY:
            return QStringLiteral("VK_ERROR_OUT_OF_POOL_MEMORY");
        default:
            return QStringLiteral("VkResult(%1)").arg(static_cast<qint32>(result));
    }
}

bool checkResult(VkResult result, const char* what, QString* error)
{
    if (result == VK_SUCCESS)
    {
        return true;
    }
    if (error != nullptr)
    {
        // 调用点传的是本仓库里写死的 UTF-8 字面量（可能含中文），必须按 UTF-8 解码；
        // 参数在文档里允许为空，这里也按空指针兜底，避免模板字符串去 strlen
        const QString call =
            what != nullptr ? QString::fromUtf8(what) : QStringLiteral("Vulkan 调用");
        *error = QStringLiteral("%1 失败：%2").arg(call, resultText(result));
    }
    return false;
}
}  // namespace my_dock::wallpaper::vulkan
