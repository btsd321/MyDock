/**
 * @file   VkShaderCompiler.hpp
 * @brief  用 glslang 把规范化 GLSL 450 编译成 Vulkan 1.1 / SPIR-V 1.3 字节码。
 *
 * @details glslang 的进程级初始化（`InitializeProcess`）只做一次；编译过程用进程级互斥锁
 *          串行化，多个设备同时编译时互不干扰。
 *
 * @note 内部头：只允许 `scene/vulkan/` 下的 .cpp 包含；本头不暴露 glslang 类型。
 */
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <optional>

namespace my_dock::wallpaper::vulkan
{
/**
 * @brief 着色器阶段。
 */
enum class ShaderStage : qint32
{
    Vertex = 0,   ///< 顶点着色器
    Fragment = 1  ///< 片元着色器
};

/**
 * @brief 编译一段 GLSL 450 源码。
 * @param stage 着色器阶段。
 * @param source 源码（UTF-8）。
 * @param name 日志与错误信息里显示的名字（如缓存键）。
 * @param error 失败原因（含 glslang 信息日志），可为 nullptr。
 * @return SPIR-V 字；语法 / 链接错误时返回 nullopt。
 */
std::optional<QList<quint32>> compileGlslToSpirv(ShaderStage stage, const QByteArray& source,
                                                 const QString& name, QString* error);
}  // namespace my_dock::wallpaper::vulkan
