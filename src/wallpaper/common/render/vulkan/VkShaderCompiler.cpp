/**
 * @file   VkShaderCompiler.cpp
 * @brief  VkShaderCompiler 实现：glslang 前端解析、链接并生成 SPIR-V。
 *
 * @note glslang 的 C++ 接口以 `std::vector<unsigned int>` 交出字节码，在本文件内转换成 QList。
 */
#include <QMutex>
#include <QMutexLocker>
#include <memory>
#include <vector>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include "wallpaper/common/render/vulkan/VkShaderCompiler.hpp"

namespace my_dock::wallpaper::vulkan
{
namespace
{
/// GLSL 版本号（`#version 450`）。
constexpr qint32 kGlslVersion = 450;

/**
 * @brief 进程级编译锁。
 * @return 锁对象。
 */
QMutex& compilerMutex()
{
    static QMutex mutex;
    return mutex;
}

/**
 * @brief 进程内只初始化一次 glslang。
 * @note 调用方已持有 `compilerMutex()`。glslang 的全局表随进程结束释放，不调用 FinalizeProcess：
 *       多个设备先后创建 / 销毁时反复初始化会让并存的设备失效。
 */
void ensureGlslangInitialized()
{
    static bool initialized = false;
    if (!initialized)
    {
        glslang::InitializeProcess();
        initialized = true;
    }
}

/**
 * @brief 阶段枚举转 glslang 枚举。
 * @param stage 阶段。
 * @return glslang 阶段。
 */
EShLanguage toLanguage(ShaderStage stage)
{
    return stage == ShaderStage::Vertex ? EShLangVertex : EShLangFragment;
}

/**
 * @brief 阶段名（错误信息用）。
 * @param stage 阶段。
 * @return `vert` 或 `frag`。
 */
QString stageName(ShaderStage stage)
{
    return stage == ShaderStage::Vertex ? QStringLiteral("vert") : QStringLiteral("frag");
}
}  // namespace

/**
 * @brief 把一段 GLSL 450 源码编译成 SPIR-V 字。
 * @param stage 着色器阶段。
 * @param source 源码（UTF-8）。
 * @param name 日志与错误信息里显示的名字（如缓存键）。
 * @param error 失败原因（含 glslang 信息日志），可为 nullptr。
 * @return SPIR-V 字；语法 / 链接错误时返回 nullopt。
 * @note `GetDefaultResources()` 在本仓库使用的 glslang 版本里声明在**全局命名空间**
 *       （`glslang/Public/ResourceLimits.h` 没有 `namespace glslang` 包裹），因此这里按全局名
 *       调用；同文件其余 glslang 接口都在 `glslang::` 里，已显式限定。
 */
std::optional<QList<quint32>> compileGlslToSpirv(ShaderStage stage, const QByteArray& source,
                                                 const QString& name, QString* error)
{
    QMutexLocker locker(&compilerMutex());
    ensureGlslangInitialized();

    const EShLanguage language = toLanguage(stage);
    auto shader = std::make_unique<glslang::TShader>(language);
    const char* text = source.constData();
    // glslang 的 C 风格接口以 int 传长度；源码长度已由 ShaderSource 限制在 1 MiB 内
    const int length = static_cast<int>(source.size());
    shader->setStringsWithLengths(&text, &length, 1);
    shader->setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientVulkan, 100);
    shader->setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
    shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);

    const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    if (!shader->parse(GetDefaultResources(), kGlslVersion, false, messages))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("着色器 %1.%2 编译失败：%3")
                         .arg(name, stageName(stage), QString::fromUtf8(shader->getInfoLog()));
        }
        return std::nullopt;
    }

    glslang::TProgram program;
    program.addShader(shader.get());
    if (!program.link(messages))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("着色器 %1.%2 链接失败：%3")
                         .arg(name, stageName(stage), QString::fromUtf8(program.getInfoLog()));
        }
        return std::nullopt;
    }

    std::vector<unsigned int> spirv;
    glslang::SpvOptions options;
    options.disableOptimizer = true;
    glslang::GlslangToSpv(*program.getIntermediate(language), spirv, &options);
    if (spirv.empty())
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("着色器 %1.%2 没有生成 SPIR-V").arg(name, stageName(stage));
        }
        return std::nullopt;
    }
    QList<quint32> words;
    words.reserve(static_cast<qsizetype>(spirv.size()));
    for (const unsigned int word : spirv)
    {
        words.append(static_cast<quint32>(word));
    }
    return words;
}
}  // namespace my_dock::wallpaper::vulkan
