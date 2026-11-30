/**
 * @file   RenderBackend.hpp
 * @brief  场景渲染后端的种类与用户偏好：Vulkan / OpenGL，以及「自动」。
 *
 * @details
 * 后端种类是 dock、壁纸辅助进程与渲染器三方共用的词汇：
 * - dock 侧只关心「偏好」（`RenderBackendPreference`），写进 `PlaybackSpec` 随
 *   `wallpaper.open` 发给辅助进程；
 * - 辅助进程按偏好调用 `rhi::createPreferredRenderDevice()` 选出实际后端
 *   （`RenderBackendKind`），`Auto` 优先 Vulkan，Vulkan 创建失败且 OpenGL 已实现时回退 OpenGL。
 * 线上与配置文件里一律用 `renderBackendPreferenceKey()` 的字符串（`auto` / `vulkan` / `opengl`），
 * 不传枚举数值。
 *
 * @note OpenGL 后端尚无实现：创建时返回空设备并报「未实现」，`Auto` 因此只会落到 Vulkan。
 */
#pragma once

#include <QString>
#include <QStringView>
#include <QtGlobal>

namespace my_dock::wallpaper
{
/**
 * @brief 实际使用的渲染后端。
 */
enum class RenderBackendKind : qint32
{
    Vulkan = 0,  ///< Vulkan 1.1+（volk 运行时加载，离屏设备）
    OpenGL = 1   ///< OpenGL 4.5 core（无实现，创建时报「未实现」）
};

/**
 * @brief 用户对渲染后端的偏好。
 */
enum class RenderBackendPreference : qint32
{
    Auto = 0,    ///< 自动：优先 Vulkan，失败时回退到已实现的其他后端
    Vulkan = 1,  ///< 只用 Vulkan，失败不回退
    OpenGL = 2   ///< 只用 OpenGL，失败不回退
};

/**
 * @brief 取后端种类的显示 / 日志名。
 * @param kind 后端种类。
 * @return `vulkan` 或 `opengl`。
 */
inline QString renderBackendKindKey(RenderBackendKind kind)
{
    return kind == RenderBackendKind::OpenGL ? QStringLiteral("opengl") : QStringLiteral("vulkan");
}

/**
 * @brief 取偏好的线上 / 配置字符串。
 * @param preference 后端偏好。
 * @return `auto`、`vulkan` 或 `opengl`。
 */
inline QString renderBackendPreferenceKey(RenderBackendPreference preference)
{
    switch (preference)
    {
        case RenderBackendPreference::Vulkan:
            return QStringLiteral("vulkan");
        case RenderBackendPreference::OpenGL:
            return QStringLiteral("opengl");
        case RenderBackendPreference::Auto:
        default:
            return QStringLiteral("auto");
    }
}

/**
 * @brief 把线上 / 配置字符串解析成偏好。
 * @param key 字符串，大小写不敏感。
 * @return 认识的值返回对应偏好；空串与不认识的值一律返回 `Auto`（手改配置不应让壁纸失效）。
 */
inline RenderBackendPreference renderBackendPreferenceFromKey(QStringView key)
{
    if (key.compare(QStringLiteral("vulkan"), Qt::CaseInsensitive) == 0)
    {
        return RenderBackendPreference::Vulkan;
    }
    if (key.compare(QStringLiteral("opengl"), Qt::CaseInsensitive) == 0)
    {
        return RenderBackendPreference::OpenGL;
    }
    return RenderBackendPreference::Auto;
}
}  // namespace my_dock::wallpaper
