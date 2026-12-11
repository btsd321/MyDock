/**
 * @file   SceneRendererImpl.hpp
 * @brief  SceneRenderer 的实现结构体：设备、缓存与效果链的状态。
 */
#pragma once

/**
 * @file   SceneRenderer.cpp
 * @brief  SceneRenderer 实现：资源读取（scene.pkg / 松散目录 / WE assets）、纹理转换与上传、
 *         按图层录制绘制并回读成 ARGB32 预乘帧。
 *
 * @details
 * - 资源按「scene.pkg → 项目目录 → WE assets」的顺序查找；文件系统路径一律在根目录内解析，
 *   含 `..` 或绝对路径的引用被拒绝；
 * - 纹理：Rgba8888 原样上传全部 mip；BC1 / BC2 / BC3 在设备支持时原样上传，否则用
 *   `decodeBlockCompressed()` 解成 RGBA8；R8 展开为 (r, r, r, 255)，RG88 展开为 (r, r, r, g)；
 *   FreeImage 封装的 PNG / JPEG 用 QImageReader 解码后由后端生成 mip；
 * - GIF 纹理每张图像上传成一个纹理，按 `TexFrame` 的子矩形取 UV，按帧时长循环；
 * - 本文件不区分后端：坐标与回读方向由 rhi 契约统一。
 */
#include <QBuffer>
#include <QHash>
#include <QImageReader>
#include <QList>
#include <QLoggingCategory>
#include <QRectF>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include <QMatrix4x4>

#include "wallpaper/common/io/SceneAssetSource.hpp"
#include "wallpaper/common/render/rhi/RenderDevice.hpp"
#include "wallpaper/common/render/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/common/render/rhi/RenderValidation.hpp"
#include "wallpaper/common/shader/ShaderSource.hpp"
#include "wallpaper/common/shader/WeShaderTranslator.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/format/TexFile.hpp"
#include "wallpaper/scene/EffectChain.hpp"
#include "wallpaper/scene/ParticleSystem.hpp"
#include "wallpaper/scene/PuppetAnimator.hpp"
#include "wallpaper/scene/SceneGraph.hpp"
#include "wallpaper/scene/SceneRenderer.hpp"
#include "wallpaper/scene/detail/SceneRendererTypes.hpp"
#include "wallpaper/source/WallpaperProject.hpp"

namespace my_dock::wallpaper::scene
{
using detail::appendParticleQuad;
using detail::EffectTargetKey;
using detail::effectTargetSize;
using detail::LayerDrawInput;
using detail::MeshBuffers;
using detail::ParticleRuntime;
using detail::PipelineHandle;
using detail::PooledTarget;
using detail::PreparedEffect;
using detail::PreparedEffectPass;
using detail::PreparedLayer;
using detail::TargetHandle;
using detail::TextureAsset;
using detail::TextureHandle;
using detail::TextureOptions;
using detail::UploadedImage;
using detail::writeEffectBuiltins;
using detail::writeTextureResolution;
using detail::writeUniform;

/**
 * @brief SceneRenderer 的内部状态。
 * @note 成员按声明逆序析构：句柄先于设备释放。
 */
struct SceneRenderer::Impl
{
    rhi::RenderDevicePtr device;      ///< 渲染设备（最后析构）
    detail::SceneAssetSource assets;  ///< 资源读取（scene.pkg / 项目目录 / WE assets）
    SceneGraph graph;                 ///< 场景图
    QHash<const format::MdlFile*, std::shared_ptr<MeshBuffers>> meshes;  ///< 模型 → 共享网格缓冲
    QHash<QString, std::shared_ptr<TextureAsset>> textures;              ///< 纹理路径 → 资源
    // 元素含只能移动的缓冲句柄，QList 的隐式共享要求可拷贝，这里用 std::vector
    std::vector<PreparedLayer> layers;                               ///< 绘制图层
    std::vector<std::unique_ptr<ParticleRuntime>> particleRuntimes;  ///< 粒子运行时（与图层同寿命）
    QHash<qint32, rhi::ShaderProgram> programs;                      ///< 混合模式 → 着色器程序
    QHash<qint32, rhi::ShaderProgram> meshPrograms;                  ///< 混合模式 → 网格着色器程序
    QHash<qint32, rhi::ShaderProgram> particlePrograms;              ///< 混合模式 → 粒子着色器程序
    std::map<qint32, rhi::ScopedHandle<PipelineHandle>>
        particlePipelines;  ///< 粒子管线（键同 pipelines）
    std::map<qint32, rhi::ScopedHandle<PipelineHandle>>
        meshPipelines;  ///< 网格管线（键同 pipelines：blend * 8 + format）
    std::map<qint32, rhi::ScopedHandle<PipelineHandle>>
        pipelines;  ///< 混合模式 + 目标格式 → 管线（键为 blend * 8 + format，句柄只能移动）
    rhi::ScopedHandle<TargetHandle> target;    ///< 输出目标
    QSize targetSize;                          ///< 输出目标尺寸
    QList<rhi::TargetHandle> externalTargets;  ///< 外部共享纹理目标（直出路径）
    QSize externalSize;                        ///< 外部目标的帧尺寸
    QSize textureLimit;                        ///< 纹理解码上限（超过它的封装图像按比例缩小后解码）
    QSize sceneSize;                           ///< 构图尺寸
    bool animated{false};                      ///< 是否含 GIF 动画纹理
    bool effectsAnimated{false};  ///< 是否有可执行的 effect 引用 `g_Time` / `g_Frametime`
    qint64 lastFrameTimeMs{-1};   ///< 上一帧的场景时间，用于算 g_Frametime
    WeProgramCache programCache;  ///< effect 着色器改写缓存（按 combo 取值区分）
    std::map<QString, rhi::ScopedHandle<PipelineHandle>>
        effectPipelines;                             ///< 着色器缓存键 → effect 管线
    QHash<QString, QString> effectPipelineFailures;  ///< 着色器缓存键 → 管线创建失败原因
    rhi::ShaderProgram copyProgram;  ///< 图层原图拷进 effect 目标用的程序（非预乘输出）
    rhi::ScopedHandle<PipelineHandle> copyPipeline;         ///< 拷贝管线（不混合）
    std::map<EffectTargetKey, PooledTarget> effectTargets;  ///< effect 中间目标池（乒乓目标与 FBO）
    qsizetype effectTargetBytes{0};  ///< 目标池占用的字节数（上限 `kMaxEffectTargetBytes`）

    /**
     * @brief 上传一张 RGBA8 / 块压缩图像。
     * @param desc 纹理描述。
     * @param data mip 数据。
     * @param imageSize 有效图像尺寸。
     * @param options 寻址与过滤方式。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果；失败时 `texture` 无效。
     */
    UploadedImage upload(rhi::TextureDesc desc, const rhi::TextureData& data, QSize imageSize,
                         const TextureOptions& options, QString* error);

    /**
     * @brief 解码 FreeImage 封装的图像并上传（后端生成 mip）。
     * @param encoded PNG / JPEG 等字节。
     * @param options 寻址与过滤方式。
     * @param sizeLimit 解码尺寸上限（像素，按比例缩小后解码）；空表示不限制。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    UploadedImage uploadEncoded(const QByteArray& encoded, const TextureOptions& options,
                                QSize sizeLimit, QString* error);

    /**
     * @brief 把一张原始 mip 图像转换成可上传的格式并上传。
     * @param tex 纹理文件（取格式与图像尺寸）。
     * @param mips 该图像的 mip 列表。
     * @param options 寻址、过滤与双通道展开方式。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    UploadedImage uploadRaw(const format::TexFile& tex, const QList<format::TexMip>& mips,
                            const TextureOptions& options, QString* error);

    /**
     * @brief 加载并上传一个纹理资源（同一路径、同一用途只上传一次）。
     * @param path 纹理资源路径。
     * @param effectInput true 时按 effect 输入上传：寻址与过滤取 TEX 标志位（未置 clampuvs 时
     *        重复寻址），RG88 按数据纹理展开；false 时按图层原图上传（钳制、线性过滤）。
     * @param error 失败原因，可为 nullptr。
     * @return 资源；读取、解析或上传失败返回空指针。
     */
    const TextureAsset* loadTexture(const QString& path, bool effectInput, QString* error);

    /**
     * @brief 取（必要时上传）一个 puppet 模型的共享网格缓冲。
     * @param model 解析好的 puppet 模型。
     * @param error 失败原因，可为 nullptr。
     * @return 共享缓冲；没有顶点 / 三角形或上传失败返回空指针（调用方退回四边形绘制）。
     * @note 顶点位置保持文件里的像素坐标（图片中心为原点、y 向上），绘制时由图层的世界变换
     *       负责缩放；因此同一模型被多个克隆图层引用时只上传一次。
     */
    const MeshBuffers* meshFor(const format::MdlFile& model, QString* error);

    /**
     * @brief 取（必要时创建）某混合模式与目标格式的管线。
     * @param blend 混合模式。
     * @param format 目标像素格式（内部目标 Rgba8、共享纹理目标 Bgra8）。
     * @param error 失败原因，可为 nullptr。
     * @return 管线句柄；创建失败返回无效句柄。
     */
    PipelineHandle pipelineFor(rhi::BlendMode blend, rhi::PixelFormat format, QString* error);

    /**
     * @brief 取（必要时创建）网格绘制用的管线（顶点缓冲输入）。
     * @param blend 混合模式。
     * @param format 目标像素格式。
     * @param error 失败原因，可为 nullptr。
     * @return 管线句柄；创建失败返回无效句柄。
     */
    PipelineHandle pipelineForMesh(rhi::BlendMode blend, rhi::PixelFormat format, QString* error);

    /**
     * @brief 取粒子绘制用的管线（按混合模式与目标格式惰性创建）。
     * @param blend 混合模式。
     * @param format 目标像素格式。
     * @param error 失败原因，可为 nullptr。
     * @return 管线；失败返回无效句柄。
     */
    PipelineHandle pipelineForParticle(rhi::BlendMode blend, rhi::PixelFormat format,
                                       QString* error);

    /**
     * @brief 建「图层原图拷进 effect 目标」用的程序与管线（惰性，只建一次）。
     * @param error 失败原因，可为 nullptr。
     * @return 已可用返回 true。
     */
    bool ensureCopyPipeline(QString* error);

    /**
     * @brief 取目标池里的一个目标，尺寸不符时重建。
     * @param key 目标键。
     * @param size 期望像素尺寸。
     * @param error 失败原因，可为 nullptr。
     * @return 目标；创建失败或超出目标池字节预算返回 nullptr。
     * @note 目标池整个场景共用一份字节预算（`kMaxEffectTargetBytes`）：超出时只让当前这个目标
     *       创建失败，调用方的 effect 链按基础纹理绘制，其它图层不受影响。
     */
    PooledTarget* pooledTarget(EffectTargetKey key, QSize size, QString* error);

    /**
     * @brief 规划一个图层的 effect 链并建好管线。
     * @param prepared 已加载纹理的图层；成功时写入 `effects`。
     * @param error 失败原因（只用于整体失败，单个 effect 失败只记日志），可为 nullptr。
     * @return 管线创建没有整体失败时返回 true。
     */
    bool prepareEffects(PreparedLayer& prepared, QString* error);

    /**
     * @brief 把图层原图渲染进一个 effect 目标。
     * @param asset 图层纹理资源。
     * @param key 目标键。
     * @param size 目标尺寸。
     * @param timeMs 场景时间（毫秒），GIF 纹理据此取帧。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool drawLayerInto(const TextureAsset& asset, EffectTargetKey key, QSize size, qint64 timeMs,
                       QString* error);

    /**
     * @brief 执行一个图层上的全部 effect，返回链的最终输出。
     * @param layerIndex 图层下标（目标池按它分槽）。
     * @param prepared 已规划 effect 的图层。
     * @param baseSize effect 目标的基础尺寸。
     * @param timeMs 场景时间（毫秒）。
     * @param out 成功时写入输出纹理与 uv。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool runEffects(qint32 layerIndex, const PreparedLayer& prepared, QSize baseSize, qint64 timeMs,
                    qreal frameSeconds, LayerDrawInput* out, QString* error);
};
}  // namespace my_dock::wallpaper::scene
