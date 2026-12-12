/**
 * @file   SceneRendererTypes.hpp
 * @brief  场景渲染器的内部类型：纹理/网格/管线缓存项、效果链与粒子运行时。
 *
 * @details
 * 场景渲染器的内部数据类型：纹理与网格的缓存项、效果链的预处理结果、粒子运行时状态，
 * 以及它们用到的纯函数（目标尺寸、像素展开、粒子四边形生成、uniform 写入）。
 */
#pragma once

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
#include "wallpaper/source/WallpaperProject.hpp"

namespace my_dock::wallpaper::scene
{
Q_DECLARE_LOGGING_CATEGORY(lcSceneRenderer)
}  // namespace my_dock::wallpaper::scene

namespace my_dock::wallpaper::scene::detail
{

using rhi::PipelineHandle;
using rhi::TargetHandle;
using rhi::TextureHandle;

/// 场景主文件的默认名（project.json 缺失或未给出 `file` 时使用）。
const QString kDefaultSceneFile = QStringLiteral("scene.json");

/**
 * @brief 写入失败原因。
 * @param error 输出位置，可为 nullptr。
 * @param message 原因。
 */
inline void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 把单通道 / 双通道像素展开成 RGBA8。
 * @param pixels 源像素（紧密排列）。
 * @param size 像素尺寸。
 * @param channels 每像素通道数（1 或 2）。
 * @param dataChannels true 时按数据纹理展开：2 通道为 (r, g, 0, 255)，与 GPU 的 RG 格式采样一致
 *        （流向图、法线图读 `.rg`）；false 时按图像展开。
 * @return RGBA8；1 通道为 (r, r, r, 255)，2 通道按 dataChannels 为 (r, g, 0, 255) 或 (r, r, r, g)。
 */
inline QByteArray expandToRgba(const QByteArray& pixels, QSize size, qint32 channels,
                               bool dataChannels)
{
    const qsizetype count = static_cast<qsizetype>(size.width()) * size.height();
    QByteArray out(count * 4, Qt::Uninitialized);
    const auto* src = reinterpret_cast<const uchar*>(pixels.constData());
    auto* dst = reinterpret_cast<uchar*>(out.data());
    for (qsizetype index = 0; index < count; ++index)
    {
        const uchar value = src[index * channels];
        if (channels == 2 && dataChannels)
        {
            dst[index * 4 + 0] = value;
            dst[index * 4 + 1] = src[index * channels + 1];
            dst[index * 4 + 2] = 0;
            dst[index * 4 + 3] = 255;
            continue;
        }
        dst[index * 4 + 0] = value;
        dst[index * 4 + 1] = value;
        dst[index * 4 + 2] = value;
        dst[index * 4 + 3] = channels == 2 ? src[index * channels + 1] : uchar{255};
    }
    return out;
}

/// TEXI 标志位：不插值（最近邻采样）。
constexpr quint32 kTexFlagNoInterpolation = 0x1U;

/// TEXI 标志位：UV 钳制在边缘（未置位时重复寻址）。
constexpr quint32 kTexFlagClampUvs = 0x2U;

/// effect 中间目标的最大边长：图层更大时按比例缩小。
constexpr qint32 kMaxEffectTargetEdge = 4096;

/// 目标池里乒乓目标的槽号（0..2）；FBO 从该值起编号。
constexpr qint32 kFboPoolSlotBase = 100;

/// 乒乓目标个数：保证总有一个既不是链输出也不是本 effect 输入的目标可写。
constexpr qint32 kPingTargetCount = 3;

/// 一个场景的 effect 中间目标池允许占用的总字节数（256 MiB）：超过后新建的目标失败，
/// 该图层的 effect 链按基础纹理绘制，不拖垮其它图层。
constexpr qsizetype kMaxEffectTargetBytes = qsizetype{256} * 1024 * 1024;

/**
 * @brief 计算图层 effect 链的中间目标尺寸。
 * @param layerSize 图层尺寸（场景像素）。
 * @return 取整后的尺寸，每边至少 1；长边超过 `kMaxEffectTargetEdge` 时等比缩小。
 */
inline QSize effectTargetSize(const QSizeF& layerSize)
{
    qreal width = qMax<qreal>(1.0, layerSize.width());
    qreal height = qMax<qreal>(1.0, layerSize.height());
    const qreal longest = qMax(width, height);
    if (longest > kMaxEffectTargetEdge)
    {
        width = width * kMaxEffectTargetEdge / longest;
        height = height * kMaxEffectTargetEdge / longest;
    }
    return QSize(qBound(1, qRound(width), kMaxEffectTargetEdge),
                 qBound(1, qRound(height), kMaxEffectTargetEdge));
}

/**
 * @brief 一张上传好的纹理图像及其在纹理里的有效区域。
 */
struct UploadedImage
{
    rhi::ScopedHandle<TextureHandle> texture;  ///< 纹理
    QSize textureSize;                         ///< 纹理第 0 级像素尺寸
    QSize imageSize;                           ///< 有效图像尺寸（不含补齐）
    QSize declaredSize;                        ///< 解码前的声明尺寸（缩放解码时大于 imageSize）
};

/**
 * @brief 一个纹理资源：一张或多张图像，GIF 纹理另带帧表。
 */
struct TextureAsset
{
    std::vector<UploadedImage> images;  ///< 图像（下标即 `TexFrame::imageId`）
    QList<format::TexFrame> frames;     ///< GIF 帧表；静态纹理为空
};

/**
 * @brief 纹理上传选项。
 */
struct TextureOptions
{
    rhi::AddressMode address{rhi::AddressMode::Clamp};  ///< 寻址方式
    bool linearFilter{true};                            ///< 是否线性过滤
    bool dataChannels{false};  ///< RG88 是否按数据纹理展开（见 `expandToRgba()`）
};

/**
 * @brief 静态纹理有效区域的 uv 矩形。
 * @param image 上传后的图像。
 * @return uv 矩形（纹理可能补齐到 2 的幂，采样只取有效区域）。
 */
inline QRectF imageUv(const UploadedImage& image)
{
    return QRectF(0.0, 0.0, static_cast<qreal>(image.imageSize.width()) / image.textureSize.width(),
                  static_cast<qreal>(image.imageSize.height()) / image.textureSize.height());
}

/**
 * @brief GIF 一帧在纹理里的子矩形 uv。
 * @param frame 帧记录。
 * @param image 帧所在图像。
 * @return uv 矩形；宽高可以是负值，表示该方向翻转。
 */
inline QRectF frameUv(const format::TexFrame& frame, const UploadedImage& image)
{
    const qreal width = qMax<qreal>(1.0, image.textureSize.width());
    const qreal height = qMax<qreal>(1.0, image.textureSize.height());
    return QRectF(frame.x / width, frame.y / height, frame.width / width, frame.height / height);
}

/**
 * @brief 准备好的一个 effect pass。
 */
struct PreparedEffectPass
{
    EffectPassPlan plan;      ///< 规划结果
    PipelineHandle pipeline;  ///< 管线（属于 `Impl::effectPipelines`）
    /// 纹理槽为 Asset 时加载好的资源（属于 `Impl::textures`），其余槽为空
    std::array<const TextureAsset*, rhi::kMaxTextureSlots> assets{};
};

/**
 * @brief 准备好的一个 effect。
 */
struct PreparedEffect
{
    qint32 id{0};                      ///< 场景里的 effect id
    QString file;                      ///< effect json 路径
    QList<EffectFboPlan> fbos;         ///< 中间 FBO
    QList<PreparedEffectPass> passes;  ///< pass（执行顺序）
    bool usesTime{false};              ///< 是否引用 `g_Time` / `g_Frametime`
};

/**
 * @brief 一个 puppet 模型的共享网格缓冲（同一模型的克隆图层共用同一份显存）。
 */
struct MeshBuffers
{
    rhi::ScopedHandle<rhi::BufferHandle> vertices;  ///< 顶点缓冲（位置为像素坐标、y 向上）
    rhi::ScopedHandle<rhi::BufferHandle> indices;   ///< 16 位索引缓冲
    qint32 indexCount{0};                           ///< 索引个数
    /// rest 世界矩阵的逆（与时间无关，打开时算一次；每帧蒙皮只做「当前姿势 × 逆」）
    QList<QMatrix4x4> restInverse;
};

/**
 * @brief 粒子图层的运行时状态：模拟器 + 每帧写入的顶点缓冲。
 */
struct ParticleRuntime
{
    ParticleSystem system;                                 ///< 粒子模拟
    std::shared_ptr<const format::ParticlePreset> preset;  ///< 时间回退时重建模拟用
    format::ParticleInstanceOverride instance;             ///< 实例覆盖倍率（重建模拟用）
    quint32 seed{0};                                       ///< 随机种子（同种子重建结果一致）
    rhi::ScopedHandle<rhi::BufferHandle> vertices;         ///< 顶点缓冲（容量按上限分配）
    qint32 vertexCount{0};                                 ///< 当前顶点数（6 的倍数）
    qint32 prewarmSteps{0};                                ///< 构造预热走掉的步数
};

/**
 * @brief 准备好的一个绘制图层。
 */
struct PreparedLayer
{
    SceneLayer layer;                    ///< 场景图层
    const TextureAsset* asset{nullptr};  ///< 纹理资源（属于 `Impl::textures`）
    QList<PreparedEffect> effects;       ///< 可执行的 effect 链（按场景顺序）
    /// 骨骼动画网格的共享缓冲（属于 `Impl::meshes`）；为空表示按四边形绘制
    const MeshBuffers* mesh{nullptr};
    /// 粒子运行时（模拟 + 每帧顶点缓冲）；为空表示不是粒子图层
    struct ParticleRuntime* particle{nullptr};
};

/**
 * @brief effect 中间目标池的键。
 */
struct EffectTargetKey
{
    qint32 layer{0};  ///< 图层下标：各图层的链输出要保留到主 pass，不能互相覆盖
    qint32 slot{0};   ///< 槽号：乒乓目标 0..2，FBO 从 `kFboPoolSlotBase` 起

    /// @brief 字典序比较（std::map 键）。
    bool operator<(const EffectTargetKey& other) const
    {
        return std::tie(layer, slot) < std::tie(other.layer, other.slot);
    }
};

/**
 * @brief 目标池里的一个目标。
 */
struct PooledTarget
{
    rhi::ScopedHandle<TargetHandle> target;  ///< 渲染目标
    QSize size;                              ///< 像素尺寸；请求尺寸变化时重建
    qsizetype bytes{0};  ///< 该目标的 RGBA8 字节数（计入 `Impl::effectTargetBytes`）
};

/**
 * @brief 一个图层本帧的绘制输入。
 */
struct LayerDrawInput
{
    TextureHandle texture;  ///< 采样的纹理（原图或 effect 链输出）
    QRectF uv;              ///< 纹理坐标矩形
};

/// 4×4 单位矩阵（列主序）。
const QList<qreal> kIdentityMatrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

/// effect pass 里每帧写入的矩阵类内置量（场景里 effect 在图层自身坐标系下执行，一律为单位阵）。
const QStringList kIdentityMatrixUniforms{
    QStringLiteral("g_ModelViewProjectionMatrix"),
    QStringLiteral("g_ModelViewProjectionMatrixInverse"),
    QStringLiteral("g_EffectModelViewProjectionMatrix"),
    QStringLiteral("g_EffectModelViewProjectionMatrixInverse"),
    QStringLiteral("g_EffectModelMatrix"),
    QStringLiteral("g_EffectTextureProjectionMatrix"),
    QStringLiteral("g_EffectTextureProjectionMatrixInverse"),
    QStringLiteral("g_ModelMatrix"),
    QStringLiteral("g_ViewProjectionMatrix")};

/**
 * @brief 写 effect pass 的内置 uniform。
 * @param program 改写结果。
 * @param timeMs 场景时间（毫秒）。
 * @param frameSeconds 距上一帧的秒数（第一帧按 1/30 秒）。
 * @param targetSize 本 pass 输出目标的像素尺寸。
 * @param block uniform 块。
 * @note 纹理分辨率由调用方按实际绑定的纹理写入。
 */
inline void writeEffectBuiltins(const WeProgram& program, qint64 timeMs, qreal frameSeconds,
                                QSize targetSize, QByteArray* block)
{
    const qreal seconds = static_cast<qreal>(qMax<qint64>(0, timeMs)) / 1000.0;
    writeWeUniformByName(program, QStringLiteral("g_Time"), {seconds}, block);
    writeWeUniformByName(program, QStringLiteral("g_Frametime"), {frameSeconds}, block);
    writeWeUniformByName(program, QStringLiteral("g_PointerPosition"), {0.5, 0.5}, block);
    writeWeUniformByName(program, QStringLiteral("g_PointerPositionLast"), {0.5, 0.5}, block);
    writeWeUniformByName(program, QStringLiteral("g_ParallaxPosition"), {0.5, 0.5}, block);
    writeWeUniformByName(program, QStringLiteral("g_TextureReductionScale"), {1.0}, block);
    const qreal width = targetSize.width();
    const qreal height = qMax(1, targetSize.height());
    writeWeUniformByName(program, QStringLiteral("g_Screen"), {width, height, width / height},
                         block);
    for (const QString& name : kIdentityMatrixUniforms)
    {
        writeWeUniformByName(program, name, kIdentityMatrix, block);
    }
}

/**
 * @brief 写一个纹理槽的分辨率内置量。
 * @param program 改写结果。
 * @param slot 纹理槽号。
 * @param size 该槽实际绑定的纹理尺寸（可能补齐到 2 的幂）。
 * @param imageSize 有效图像尺寸（不含补齐）。
 * @param block uniform 块。
 * @note WE 的 `g_TextureNResolution` 是 `(纹理宽, 纹理高, 图像宽, 图像高)`，不是
 *       `(宽, 高, 1/宽, 1/高)`：WE 自己的着色器写着
 *       `float unpaddedWidth = g_Texture0Resolution.z / g_Texture0Resolution.x;`，
 *       `shake.vert` 也用 `uv * g_Texture1Resolution.z / g_Texture1Resolution.x` 做「未补齐」缩放，
 *       所以 `.z/.x` 必须是 ≤ 1 的「图像宽 / 纹理宽」。写成 `1/宽` 会把 UV 压到接近 0，
 *       采样恒为纹理角落（方向掩码的角落正好是中性值），shake / waterwaves 就一动不动。
 */
inline void writeTextureResolution(const WeProgram& program, qint32 slot, QSize size,
                                   QSize imageSize, QByteArray* block)
{
    const qreal width = qMax(1, size.width());
    const qreal height = qMax(1, size.height());
    const qreal imageWidth = imageSize.isValid() ? imageSize.width() : width;
    const qreal imageHeight = imageSize.isValid() ? imageSize.height() : height;
    writeWeUniformByName(program, QStringLiteral("g_Texture%1Resolution").arg(slot),
                         {width, height, imageWidth, imageHeight}, block);
}

/**
 * @brief 计算 FBO 尺寸。
 * @param base 图层 effect 目标尺寸。
 * @param scale 缩小倍数（至少 1）。
 * @return 每边向上取整、至少 1 像素。
 */
inline QSize fboSize(QSize base, qint32 scale)
{
    const qint32 divisor = qMax(1, scale);
    return QSize(qMax(1, (base.width() + divisor - 1) / divisor),
                 qMax(1, (base.height() + divisor - 1) / divisor));
}

/**
 * @brief 一个粒子顶点：位置 + 贴图坐标 + 顶点色（预乘 alpha）。
 */
struct ParticleVertex
{
    float x{0.0F};
    float y{0.0F};
    float u{0.0F};
    float v{0.0F};
    float r{0.0F};
    float g{0.0F};
    float b{0.0F};
    float a{0.0F};
};

/**
 * @brief 把一个粒子展开成 6 个顶点（两个三角形）追加到缓冲。
 * @param out 顶点字节（每个顶点 `kParticleVertexBytes` 字节）。
 * @param particle 粒子状态。
 * @param frames 雪碧图帧数（按帧号取 uv 子区间）。
 * @param frameSize 单帧的像素尺寸（来自 `.tex-json`）；为空时按整张纹理一帧处理。
 * @param textureSize 纹理实际像素尺寸（uv 归一用，可能补齐到 2 的幂）。
 * @param imageSize 有效图像尺寸（网格行列数按它算）；为空时按 `textureSize`。
 * @param sequenceMultiplier preset 的 `sequencemultiplier`（决定整段动画在寿命里循环几次）。
 * @param randomFrame `animationmode` 为 `randomframe` 时按出生时的随机种子固定一帧。
 * @param tint 图层颜色乘子。
 * @param alpha 图层透明度。
 * @note WE 的图集是网格：列数 = 纹理宽 / 单帧宽、行数 = 纹理高 / 单帧高，
 *       帧号按行优先排列；四边形宽度 = size，高 = size × 单帧高宽比。
 */
inline void appendParticleQuad(QByteArray* out, const ParticleState& particle, qint32 frames,
                               QSizeF frameSize, QSize textureSize, QSize imageSize,
                               qreal sequenceMultiplier, bool randomFrame, const QColor& tint,
                               qreal alpha)
{
    // 单帧尺寸缺失时按「frames 帧横向平铺」处理，这样仍能逐帧取图，而不是整张图集贴一个粒子
    const bool tiled = frameSize.isValid() && !frameSize.isEmpty();
    const QSizeF frame =
        tiled
            ? frameSize
            : QSizeF(static_cast<qreal>(textureSize.width()) / static_cast<qreal>(qMax(1, frames)),
                     static_cast<qreal>(textureSize.height()));
    const qreal frameRatio = frame.height() / frame.width();
    const float halfWidth = static_cast<float>(qMax(0.0, particle.size) * 0.5);
    const float halfHeight =
        static_cast<float>(qMax(0.0, particle.size) * 0.5 * qMax(0.01, frameRatio));
    /**
     * @brief 由三维旋转合成的贴片基向量（WE 的 `ComputeParticleTangents()`）。
     * @note 顺序是 `Rz(z) * Rx(x) * Ry(y)`：先绕 Y（偏航）、再绕 X（俯仰）、最后绕
     * Z（画面内旋转）。 绕 X / Y 时基向量会倾斜出 Z 分量，正交投影回画面后贴片的宽或高按 cos 收缩，
     *       视觉上就是花瓣在空间里翻面。
     */
    const float cosX = static_cast<float>(std::cos(particle.rotation.x()));
    const float sinX = static_cast<float>(std::sin(particle.rotation.x()));
    const float cosY = static_cast<float>(std::cos(particle.rotation.y()));
    const float sinY = static_cast<float>(std::sin(particle.rotation.y()));
    const float cosZ = static_cast<float>(std::cos(particle.rotation.z()));
    const float sinZ = static_cast<float>(std::sin(particle.rotation.z()));
    // Rz(z) * Rx(x) * Ry(y) 的第一、二列即贴片的 right / up 基向量（第三列是法线，
    // 正交投影下用不到）。推导：先 Ry 再 Rx 得 [[cosY,0,sinY],[sinX*sinY,cosX,-sinX*cosY],
    // [-cosX*sinY,sinX,cosX*cosY]]，再左乘 Rz 取前两列。
    const std::array<float, 3> right{cosZ * cosY - sinZ * sinX * sinY,
                                     sinZ * cosY + cosZ * sinX * sinY, -cosX * sinY};
    const std::array<float, 3> up{-sinZ * cosX, cosZ * cosX, sinX};
    const qint32 frameIndex =
        randomFrame
            ? qBound(0, static_cast<qint32>(particle.frameSeed * frames), qMax(0, frames - 1))
            : particleSpriteFrame(particle.age, particle.lifetime, frames, sequenceMultiplier);
    // 图集网格按**未补齐**的图像尺寸算行数（纹理可能补齐到 2 的幂），
    // uv 则按单帧像素在纹理里的实际位置归一
    const QSize grid = imageSize.isValid() && !imageSize.isEmpty() ? imageSize : textureSize;
    const qint32 columns = qMax(1, qRound(grid.width() / frame.width()));
    const qint32 rows = qMax(1, qRound(grid.height() / frame.height()));
    const qint32 column = frameIndex % columns;
    const qint32 row = qMin(frameIndex / columns, rows - 1);
    const float u0 =
        static_cast<float>(static_cast<qreal>(column) * frame.width() / textureSize.width());
    const float u1 =
        static_cast<float>(static_cast<qreal>(column + 1) * frame.width() / textureSize.width());
    const float v0 =
        static_cast<float>(static_cast<qreal>(row) * frame.height() / textureSize.height());
    const float v1 =
        static_cast<float>(static_cast<qreal>(row + 1) * frame.height() / textureSize.height());
    // 输出直通颜色：预乘与否交给着色器（预乘混合路径）与混合状态（非预乘路径）各做一次
    const float opacity =
        static_cast<float>(qBound(0.0, particle.alpha * alpha * particle.color.alphaF(), 1.0));
    const float red = static_cast<float>(particle.color.redF()) * static_cast<float>(tint.redF());
    const float green =
        static_cast<float>(particle.color.greenF()) * static_cast<float>(tint.greenF());
    const float blue =
        static_cast<float>(particle.color.blueF()) * static_cast<float>(tint.blueF());

    const std::array<std::array<float, 2>, 4> corners{
        std::array<float, 2>{-halfWidth, -halfHeight}, std::array<float, 2>{halfWidth, -halfHeight},
        std::array<float, 2>{-halfWidth, halfHeight}, std::array<float, 2>{halfWidth, halfHeight}};
    const std::array<std::array<float, 2>, 4> uvs{
        std::array<float, 2>{u0, v1}, std::array<float, 2>{u1, v1}, std::array<float, 2>{u0, v0},
        std::array<float, 2>{u1, v0}};
    const std::array<qint32, 6> order{0, 1, 2, 2, 1, 3};
    for (const qint32 index : order)
    {
        const std::array<float, 2>& corner = corners.at(static_cast<size_t>(index));
        const std::array<float, 2>& uv = uvs.at(static_cast<size_t>(index));
        // 四角 = 中心 + right × 横向半宽 + up × 纵向半高（角点的符号已按 y 向下折进来，
        // 因此这里与 WE 的 `- up * (v-0.5)` 等价，全零旋转时退化回原来的二维旋转）
        const float offsetX = right.at(0) * corner.at(0) + up.at(0) * corner.at(1);
        const float offsetY = right.at(1) * corner.at(0) + up.at(1) * corner.at(1);
        const ParticleVertex vertex{static_cast<float>(particle.position.x()) + offsetX,
                                    static_cast<float>(particle.position.y()) + offsetY,
                                    uv[0],
                                    uv[1],
                                    red,
                                    green,
                                    blue,
                                    opacity};
        out->append(reinterpret_cast<const char*>(&vertex), static_cast<qsizetype>(sizeof(vertex)));
    }
}

/**
 * @brief 按名字把 float 数组写进 uniform 块。
 * @param program 着色器程序（反射信息）。
 * @param name 成员名。
 * @param values 数据。
 * @param count float 个数。
 * @param block uniform 块。
 */
inline void writeUniform(const rhi::ShaderProgram& program, const QString& name,
                         const float* values, qint32 count, QByteArray* block)
{
    for (const rhi::UniformMember& member : program.uniforms)
    {
        const qint32 bytes = count * static_cast<qint32>(sizeof(float));
        if (member.name == name && member.size >= bytes && member.offset + bytes <= block->size())
        {
            std::memcpy(block->data() + member.offset, values, static_cast<size_t>(bytes));
            return;
        }
    }
}
}  // namespace my_dock::wallpaper::scene::detail
