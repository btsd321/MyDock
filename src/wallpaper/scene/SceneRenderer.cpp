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
#include "wallpaper/source/WallpaperProject.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcSceneRenderer, "mydock.wallpaper.scene")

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
void setError(QString* error, const QString& message)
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
QByteArray expandToRgba(const QByteArray& pixels, QSize size, qint32 channels, bool dataChannels)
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
QSize effectTargetSize(const QSizeF& layerSize)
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
QRectF imageUv(const UploadedImage& image)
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
QRectF frameUv(const format::TexFrame& frame, const UploadedImage& image)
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
void writeEffectBuiltins(const WeProgram& program, qint64 timeMs, qreal frameSeconds,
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
void writeTextureResolution(const WeProgram& program, qint32 slot, QSize size, QSize imageSize,
                            QByteArray* block)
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
QSize fboSize(QSize base, qint32 scale)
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
void appendParticleQuad(QByteArray* out, const ParticleState& particle, qint32 frames,
                        QSizeF frameSize, QSize textureSize, QSize imageSize,
                        qreal sequenceMultiplier, bool randomFrame, const QColor& tint, qreal alpha)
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
    const float cos = static_cast<float>(std::cos(particle.angle));
    const float sin = static_cast<float>(std::sin(particle.angle));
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
        const ParticleVertex vertex{particle.position.x() + corner[0] * cos - corner[1] * sin,
                                    particle.position.y() + corner[0] * sin + corner[1] * cos,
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
void writeUniform(const rhi::ShaderProgram& program, const QString& name, const float* values,
                  qint32 count, QByteArray* block)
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

}  // namespace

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
                         const TextureOptions& options, QString* error)
    {
        desc.address = options.address;
        desc.linearFilter = options.linearFilter;
        UploadedImage image;
        image.texture = rhi::ScopedHandle<TextureHandle>(device.get(),
                                                         device->createTexture(desc, data, error));
        image.textureSize = desc.size;
        image.imageSize = imageSize.isEmpty() ? desc.size : imageSize.boundedTo(desc.size);
        // 原始 mip 路径没有缩放：声明尺寸就是有效图像尺寸；封装图像路径会再覆盖它
        image.declaredSize = image.imageSize;
        return image;
    }

    /**
     * @brief 解码 FreeImage 封装的图像并上传（后端生成 mip）。
     * @param encoded PNG / JPEG 等字节。
     * @param options 寻址与过滤方式。
     * @param sizeLimit 解码尺寸上限（像素，按比例缩小后解码）；空表示不限制。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    UploadedImage uploadEncoded(const QByteArray& encoded, const TextureOptions& options,
                                QSize sizeLimit, QString* error)
    {
        QBuffer buffer;
        buffer.setData(encoded);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const QSize size = reader.size();
        if (size.isEmpty() || size.width() > rhi::kMaxTextureEdge ||
            size.height() > rhi::kMaxTextureEdge)
        {
            setError(
                error,
                QStringLiteral("封装图像尺寸非法：%1x%2").arg(size.width()).arg(size.height()));
            return {};
        }
        // 边长合法不代表解码后的大小可接受：一张小体积 PNG 可以声明 16384²，
        // 解码后是 1 GiB。先按声明尺寸卡住总字节数，解码后再按实际尺寸复核。
        const qint64 budget = static_cast<qint64>(format::kMaxPkgEntryBytes);
        const auto decodedBytes = [](QSize imageSize) -> qint64
        {
            return static_cast<qint64>(imageSize.width()) * imageSize.height() * 4;
        };
        if (decodedBytes(size) > budget)
        {
            setError(
                error,
                QStringLiteral("封装图像解码后过大：%1x%2").arg(size.width()).arg(size.height()));
            return {};
        }
        // 大图按上限缩小：JPEG 能按 DCT 缩放直接解出目标尺寸，解码成本随像素数下降；
        // PNG 等格式忽略该请求，解完仍是原尺寸，下面再统一缩到上限，省下纹理显存与上传量
        rhi::TextureDesc desc;
        QSize scaledSize;
        if (!sizeLimit.isEmpty())
        {
            const qreal scale = qMin(static_cast<qreal>(sizeLimit.width()) / size.width(),
                                     static_cast<qreal>(sizeLimit.height()) / size.height());
            if (scale < 1.0)
            {
                scaledSize = QSize(qMax(1, qRound(size.width() * scale)),
                                   qMax(1, qRound(size.height() * scale)));
                reader.setScaledSize(scaledSize);
            }
        }
        QImage decoded = reader.read();
        if (decoded.isNull())
        {
            setError(error, QStringLiteral("封装图像解码失败：%1").arg(reader.errorString()));
            return {};
        }
        if (!scaledSize.isEmpty() && decoded.size() != scaledSize)
        {
            decoded = decoded.scaled(scaledSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
        if (decodedBytes(decoded.size()) > budget)
        {
            setError(error, QStringLiteral("封装图像解码后过大：%1x%2")
                                .arg(decoded.width())
                                .arg(decoded.height()));
            return {};
        }
        decoded = decoded.convertToFormat(QImage::Format_RGBA8888);
        desc.size = decoded.size();
        desc.format = rhi::PixelFormat::Rgba8;
        desc.mipLevels = qMin(rhi::maxMipLevels(desc.size), rhi::kMaxMipLevels);
        desc.generateMipmaps = desc.mipLevels > 1;
        rhi::TextureData data;
        QByteArray pixels(static_cast<qsizetype>(desc.size.width()) * desc.size.height() * 4,
                          Qt::Uninitialized);
        const qsizetype rowBytes = static_cast<qsizetype>(desc.size.width()) * 4;
        for (qint32 row = 0; row < desc.size.height(); ++row)
        {
            std::memcpy(pixels.data() + row * rowBytes, decoded.constScanLine(row),
                        static_cast<size_t>(rowBytes));
        }
        data.mips.append(pixels);
        UploadedImage uploaded = upload(desc, data, desc.size, options, error);
        // 图层与构图尺寸的回退要按声明尺寸算：缩小解码不改变图层在场景里的大小
        uploaded.declaredSize = size;
        return uploaded;
    }

    /**
     * @brief 把一张原始 mip 图像转换成可上传的格式并上传。
     * @param tex 纹理文件（取格式与图像尺寸）。
     * @param mips 该图像的 mip 列表。
     * @param options 寻址、过滤与双通道展开方式。
     * @param error 失败原因，可为 nullptr。
     * @return 上传结果。
     */
    UploadedImage uploadRaw(const format::TexFile& tex, const QList<format::TexMip>& mips,
                            const TextureOptions& options, QString* error)
    {
        if (mips.isEmpty() || mips.constFirst().size.isEmpty())
        {
            setError(error, QStringLiteral("纹理没有 mip 数据"));
            return {};
        }
        const QSize base = mips.constFirst().size;
        rhi::PixelFormat native = rhi::PixelFormat::Rgba8;
        bool block = false;
        switch (tex.format)
        {
            case format::TexPixelFormat::Rgba8888:
                native = rhi::PixelFormat::Rgba8;
                break;
            case format::TexPixelFormat::Dxt1:
                native = rhi::PixelFormat::Bc1;
                block = true;
                break;
            case format::TexPixelFormat::Dxt3:
                native = rhi::PixelFormat::Bc2;
                block = true;
                break;
            case format::TexPixelFormat::Dxt5:
                native = rhi::PixelFormat::Bc3;
                block = true;
                break;
            case format::TexPixelFormat::R8:
            case format::TexPixelFormat::Rg88:
                native = rhi::PixelFormat::Rgba8;
                break;
            case format::TexPixelFormat::Unknown:
            default:
                setError(error, QStringLiteral("不支持的纹理像素格式：%1")
                                    .arg(static_cast<qint32>(tex.format)));
                return {};
        }
        const bool keepBlocks = block && device->supportsFormat(native);
        const rhi::PixelFormat uploadFormat = keepBlocks ? native : rhi::PixelFormat::Rgba8;

        rhi::TextureDesc desc;
        desc.size = base;
        desc.format = uploadFormat;
        rhi::TextureData data;
        // R8 / RG88 展开成 RGBA8 后是 4 倍字节：解析层的单文件上限只统计存储字节，
        // 这里按展开后的字节累计卡住整张纹理，超了就整张跳过（不让它占满 CPU 与显存）
        qint64 expandedBytes = 0;
        // 逐级转换；某一级尺寸与减半规则不符时停在上一级，避免把坏数据交给后端
        for (qsizetype level = 0; level < mips.size() && level < rhi::kMaxMipLevels; ++level)
        {
            const format::TexMip& mip = mips.at(level);
            if (mip.size != rhi::mipSize(base, static_cast<qint32>(level)))
            {
                break;
            }
            QByteArray bytes;
            if (keepBlocks)
            {
                const qint64 expected = rhi::mipByteSize(native, mip.size);
                if (mip.pixels.size() < expected)
                {
                    break;
                }
                bytes = mip.pixels.left(static_cast<qsizetype>(expected));
            }
            else if (block)
            {
                std::optional<QByteArray> decoded =
                    format::decodeBlockCompressed(tex.format, mip.size, mip.pixels, error);
                if (!decoded.has_value())
                {
                    break;
                }
                bytes = std::move(*decoded);
            }
            else
            {
                const qint32 channels = tex.format == format::TexPixelFormat::R8     ? 1
                                        : tex.format == format::TexPixelFormat::Rg88 ? 2
                                                                                     : 4;
                const qint64 expected =
                    static_cast<qint64>(mip.size.width()) * mip.size.height() * channels;
                if (mip.pixels.size() < expected)
                {
                    break;
                }
                if (channels == 4)
                {
                    bytes = mip.pixels.left(static_cast<qsizetype>(expected));
                }
                else
                {
                    const qint64 expanded =
                        static_cast<qint64>(mip.size.width()) * mip.size.height() * 4;
                    if (expandedBytes + expanded > format::kMaxPkgEntryBytes)
                    {
                        qCWarning(lcSceneRenderer).noquote()
                            << "单通道纹理展开后超过" << format::kMaxPkgEntryBytes << "字节，跳过"
                            << QStringLiteral("%1x%2").arg(base.width()).arg(base.height());
                        setError(error, QStringLiteral("纹理展开后超过 %1 字节")
                                            .arg(format::kMaxPkgEntryBytes));
                        return {};
                    }
                    expandedBytes += expanded;
                    bytes = expandToRgba(mip.pixels, mip.size, channels, options.dataChannels);
                }
            }
            data.mips.append(bytes);
        }
        if (data.mips.isEmpty())
        {
            if (error != nullptr && error->isEmpty())
            {
                *error = QStringLiteral("纹理第 0 级数据不完整");
            }
            return {};
        }
        desc.mipLevels = static_cast<qint32>(data.mips.size());
        return upload(desc, data, tex.imageSize, options, error);
    }

    /**
     * @brief 加载并上传一个纹理资源（同一路径、同一用途只上传一次）。
     * @param path 纹理资源路径。
     * @param effectInput true 时按 effect 输入上传：寻址与过滤取 TEX 标志位（未置 clampuvs 时
     *        重复寻址），RG88 按数据纹理展开；false 时按图层原图上传（钳制、线性过滤）。
     * @param error 失败原因，可为 nullptr。
     * @return 资源；读取、解析或上传失败返回空指针。
     */
    const TextureAsset* loadTexture(const QString& path, bool effectInput, QString* error)
    {
        const QString key = effectInput ? path + QStringLiteral("|effect") : path;
        const auto found = textures.constFind(key);
        if (found != textures.constEnd())
        {
            return found->get();
        }
        const std::optional<QByteArray> bytes = assets.read(path);
        if (!bytes.has_value())
        {
            setError(error, QStringLiteral("纹理缺失：%1").arg(path));
            return nullptr;
        }
        const std::optional<format::TexFile> tex = format::parseTexFile(*bytes, error);
        if (!tex.has_value())
        {
            return nullptr;
        }
        if (tex->isVideoMp4)
        {
            setError(error, QStringLiteral("视频纹理不支持：%1").arg(path));
            return nullptr;
        }
        TextureOptions options;
        if (effectInput)
        {
            options.address = (tex->flags & kTexFlagClampUvs) != 0U ? rhi::AddressMode::Clamp
                                                                    : rhi::AddressMode::Repeat;
            options.linearFilter = (tex->flags & kTexFlagNoInterpolation) == 0U;
            options.dataChannels = true;
        }
        auto asset = std::make_shared<TextureAsset>();
        // 动画纹理的帧表是原始像素坐标（见 `format::TexFrame`），帧 uv 用 `textureSize`
        // 换算：缩放解码会让帧矩形错位，这类纹理因此整尺寸解码
        const QSize limit = tex->frames.isEmpty() ? textureLimit : QSize();
        for (const format::TexImage& image : tex->images)
        {
            UploadedImage uploaded = image.encodedImage.isEmpty()
                                         ? uploadRaw(*tex, image.mips, options, error)
                                         : uploadEncoded(image.encodedImage, options, limit, error);
            if (!uploaded.texture.isValid())
            {
                return nullptr;
            }
            asset->images.push_back(std::move(uploaded));
        }
        if (asset->images.empty())
        {
            setError(error, QStringLiteral("纹理没有图像：%1").arg(path));
            return nullptr;
        }
        if (tex->isAnimated() && tex->frames.size() > 1)
        {
            asset->frames = tex->frames;
        }
        const TextureAsset* result = asset.get();
        textures.insert(key, std::move(asset));
        return result;
    }

    /**
     * @brief 取（必要时上传）一个 puppet 模型的共享网格缓冲。
     * @param model 解析好的 puppet 模型。
     * @param error 失败原因，可为 nullptr。
     * @return 共享缓冲；没有顶点 / 三角形或上传失败返回空指针（调用方退回四边形绘制）。
     * @note 顶点位置保持文件里的像素坐标（图片中心为原点、y 向上），绘制时由图层的世界变换
     *       负责缩放；因此同一模型被多个克隆图层引用时只上传一次。
     */
    const MeshBuffers* meshFor(const format::MdlFile& model, QString* error)
    {
        const auto found = meshes.constFind(&model);
        if (found != meshes.constEnd())
        {
            return found.value().get();
        }
        if (model.vertices.isEmpty() || model.triangles.isEmpty())
        {
            setError(error, QStringLiteral("puppet 模型没有顶点或三角形"));
            return nullptr;
        }
        QByteArray vertices;
        vertices.reserve(static_cast<qsizetype>(model.vertices.size()) * rhi::kSkinnedVertexBytes);
        for (const format::MdlVertex& vertex : model.vertices)
        {
            const float position[2] = {static_cast<float>(vertex.position.x()),
                                       static_cast<float>(vertex.position.y())};
            const float uv[2] = {static_cast<float>(vertex.uv.x()),
                                 static_cast<float>(vertex.uv.y())};
            vertices.append(reinterpret_cast<const char*>(position), sizeof(position));
            vertices.append(reinterpret_cast<const char*>(uv), sizeof(uv));
            const quint32 bones[4] = {
                static_cast<quint32>(vertex.bones.at(0)), static_cast<quint32>(vertex.bones.at(1)),
                static_cast<quint32>(vertex.bones.at(2)), static_cast<quint32>(vertex.bones.at(3))};
            vertices.append(reinterpret_cast<const char*>(bones), sizeof(bones));
            const float weights[4] = {
                static_cast<float>(vertex.weights.at(0)), static_cast<float>(vertex.weights.at(1)),
                static_cast<float>(vertex.weights.at(2)), static_cast<float>(vertex.weights.at(3))};
            vertices.append(reinterpret_cast<const char*>(weights), sizeof(weights));
        }
        QByteArray indices;
        indices.reserve(static_cast<qsizetype>(model.triangles.size()) * 6);
        for (const std::array<quint16, 3>& triangle : model.triangles)
        {
            indices.append(reinterpret_cast<const char*>(triangle.data()),
                           static_cast<qsizetype>(sizeof(quint16) * triangle.size()));
        }
        auto buffers = std::make_shared<MeshBuffers>();
        buffers->vertices = rhi::ScopedHandle<rhi::BufferHandle>(
            device.get(), device->createBuffer(rhi::BufferKind::Vertex, vertices,
                                               rhi::kSkinnedVertexBytes, error));
        buffers->indices = rhi::ScopedHandle<rhi::BufferHandle>(
            device.get(), device->createBuffer(rhi::BufferKind::Index, indices, 2, error));
        if (!buffers->vertices.isValid() || !buffers->indices.isValid())
        {
            // 任意一个缓冲失败就整体放弃：只留顶点缓冲会让绘制走网格路径却缺少索引
            if (error != nullptr && error->isEmpty())
            {
                *error = QStringLiteral("puppet 网格缓冲创建失败");
            }
            return nullptr;
        }
        buffers->indexCount = static_cast<qint32>(model.triangles.size() * 3);
        buffers->restInverse = puppetRestInverseWorldMatrices(model);
        const MeshBuffers* result = buffers.get();
        meshes.insert(&model, std::move(buffers));
        return result;
    }

    /**
     * @brief 取（必要时创建）某混合模式与目标格式的管线。
     * @param blend 混合模式。
     * @param format 目标像素格式（内部目标 Rgba8、共享纹理目标 Bgra8）。
     * @param error 失败原因，可为 nullptr。
     * @return 管线句柄；创建失败返回无效句柄。
     */
    PipelineHandle pipelineFor(rhi::BlendMode blend, rhi::PixelFormat format, QString* error)
    {
        // 管线键要同时区分混合模式与目标格式：同一混合模式的 Rgba8 / Bgra8 管线不能互用；
        // 着色器程序只与混合模式有关，主 pass 用 programs[blend] 取，键不要跟着格式变
        const qint32 programKey = static_cast<qint32>(blend);
        const qint32 key = programKey * 8 + static_cast<qint32>(format);
        const auto found = pipelines.find(key);
        if (found != pipelines.end())
        {
            return found->second.get();
        }
        // Opaque / Normal 走预乘输出；Translucent / Additive 由混合因子乘 alpha
        const bool premultiplied =
            blend == rhi::BlendMode::Opaque || blend == rhi::BlendMode::Normal;
        rhi::ShaderProgram program = layerProgram(premultiplied);
        rhi::PipelineDesc desc;
        desc.blend = blend;
        desc.targetFormat = format;
        const PipelineHandle handle = device->createPipeline(desc, program, error);
        if (!handle.isValid())
        {
            return {};
        }
        programs.insert(programKey, program);
        pipelines.emplace(key, rhi::ScopedHandle<PipelineHandle>(device.get(), handle));
        return handle;
    }

    /**
     * @brief 取（必要时创建）网格绘制用的管线（顶点缓冲输入）。
     * @param blend 混合模式。
     * @param format 目标像素格式。
     * @param error 失败原因，可为 nullptr。
     * @return 管线句柄；创建失败返回无效句柄。
     */
    PipelineHandle pipelineForMesh(rhi::BlendMode blend, rhi::PixelFormat format, QString* error)
    {
        const qint32 programKey = static_cast<qint32>(blend);
        const qint32 key = programKey * 8 + static_cast<qint32>(format);
        const auto found = meshPipelines.find(key);
        if (found != meshPipelines.end())
        {
            return found->second.get();
        }
        const bool premultiplied =
            blend == rhi::BlendMode::Opaque || blend == rhi::BlendMode::Normal;
        rhi::ShaderProgram program = meshProgram(premultiplied, kMaxMeshBones);
        rhi::PipelineDesc desc;
        desc.blend = blend;
        desc.targetFormat = format;
        desc.meshInput = true;
        const PipelineHandle handle = device->createPipeline(desc, program, error);
        if (!handle.isValid())
        {
            return {};
        }
        meshPrograms.insert(programKey, program);
        meshPipelines.emplace(key, rhi::ScopedHandle<PipelineHandle>(device.get(), handle));
        return handle;
    }

    /**
     * @brief 取粒子绘制用的管线（按混合模式与目标格式惰性创建）。
     * @param blend 混合模式。
     * @param format 目标像素格式。
     * @param error 失败原因，可为 nullptr。
     * @return 管线；失败返回无效句柄。
     */
    PipelineHandle pipelineForParticle(rhi::BlendMode blend, rhi::PixelFormat format,
                                       QString* error)
    {
        const qint32 programKey = static_cast<qint32>(blend);
        const qint32 key = programKey * 8 + static_cast<qint32>(format);
        const auto found = particlePipelines.find(key);
        if (found != particlePipelines.end())
        {
            return found->second.get();
        }
        const bool premultiplied =
            blend == rhi::BlendMode::Opaque || blend == rhi::BlendMode::Normal;
        rhi::ShaderProgram program = particleProgram(premultiplied);
        rhi::PipelineDesc desc;
        desc.blend = blend;
        desc.targetFormat = format;
        desc.particleInput = true;
        const PipelineHandle handle = device->createPipeline(desc, program, error);
        if (!handle.isValid())
        {
            return {};
        }
        particlePrograms.insert(programKey, program);
        particlePipelines.emplace(key, rhi::ScopedHandle<PipelineHandle>(device.get(), handle));
        return handle;
    }

    /**
     * @brief 建「图层原图拷进 effect 目标」用的程序与管线（惰性，只建一次）。
     * @param error 失败原因，可为 nullptr。
     * @return 已可用返回 true。
     */
    bool ensureCopyPipeline(QString* error)
    {
        if (copyPipeline.isValid())
        {
            return true;
        }
        copyProgram = layerProgram(false);
        rhi::PipelineDesc desc;
        desc.blend = rhi::BlendMode::Opaque;
        desc.targetFormat = rhi::PixelFormat::Rgba8;
        const PipelineHandle handle = device->createPipeline(desc, copyProgram, error);
        if (!handle.isValid())
        {
            return false;
        }
        copyPipeline = rhi::ScopedHandle<PipelineHandle>(device.get(), handle);
        return true;
    }

    /**
     * @brief 取目标池里的一个目标，尺寸不符时重建。
     * @param key 目标键。
     * @param size 期望像素尺寸。
     * @param error 失败原因，可为 nullptr。
     * @return 目标；创建失败或超出目标池字节预算返回 nullptr。
     * @note 目标池整个场景共用一份字节预算（`kMaxEffectTargetBytes`）：超出时只让当前这个目标
     *       创建失败，调用方的 effect 链按基础纹理绘制，其它图层不受影响。
     */
    PooledTarget* pooledTarget(EffectTargetKey key, QSize size, QString* error)
    {
        const auto found = effectTargets.find(key);
        if (found != effectTargets.end() && found->second.size == size)
        {
            return &found->second;
        }
        const qsizetype bytes = static_cast<qsizetype>(size.width()) * size.height() * 4;
        const qsizetype existing = found != effectTargets.end() ? found->second.bytes : 0;
        if (effectTargetBytes - existing + bytes > kMaxEffectTargetBytes)
        {
            qCWarning(lcSceneRenderer).noquote()
                << "effect 目标池超过字节预算，跳过目标" << size << "（已用" << effectTargetBytes
                << "字节，上限" << kMaxEffectTargetBytes << "）";
            setError(error, QStringLiteral("effect 中间目标超过场景预算（%1 MiB）")
                                .arg(kMaxEffectTargetBytes / (1024 * 1024)));
            return nullptr;
        }
        TargetHandle handle = device->createRenderTarget(size, rhi::PixelFormat::Rgba8, error);
        if (!handle.isValid())
        {
            return nullptr;
        }
        PooledTarget pooled;
        pooled.target = rhi::ScopedHandle<TargetHandle>(device.get(), handle);
        pooled.size = size;
        pooled.bytes = bytes;
        effectTargetBytes = effectTargetBytes - existing + bytes;
        effectTargets[key] = std::move(pooled);
        return &effectTargets[key];
    }

    /**
     * @brief 规划一个图层的 effect 链并建好管线。
     * @param prepared 已加载纹理的图层；成功时写入 `effects`。
     * @param error 失败原因（只用于整体失败，单个 effect 失败只记日志），可为 nullptr。
     * @return 管线创建没有整体失败时返回 true。
     */
    bool prepareEffects(PreparedLayer& prepared, QString* error)
    {
        if (prepared.layer.effects.isEmpty() || !ensureCopyPipeline(error))
        {
            return prepared.layer.effects.isEmpty();
        }
        const AssetReader reader = [this](const QString& path)
        {
            return assets.read(path);
        };
        qint32 planned = 0;
        for (const format::SceneEffect& effect : std::as_const(prepared.layer.effects))
        {
            if (planned >= kMaxLayerEffects)
            {
                qCInfo(lcSceneRenderer).noquote()
                    << "图层" << prepared.layer.objectId << "的 effect 超过" << kMaxLayerEffects
                    << "个，其余跳过";
                break;
            }
            QString planError;
            const std::optional<EffectPlan> plan =
                planEffect(effect, reader, &programCache, &planError);
            if (!plan.has_value())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "跳过 effect" << effect.file << "（对象" << prepared.layer.objectId << "）："
                    << planError;
                continue;
            }
            PreparedEffect effectOut;
            effectOut.id = plan->id;
            effectOut.file = plan->file;
            effectOut.fbos = plan->fbos;
            effectOut.usesTime = plan->usesTime;
            bool ok = true;
            for (const EffectPassPlan& passPlan : plan->passes)
            {
                const QString& cacheKey = passPlan.program.program.cacheKey;
                if (effectPipelineFailures.contains(cacheKey))
                {
                    qCWarning(lcSceneRenderer).noquote()
                        << "跳过 effect" << effect.file << "的 pass："
                        << effectPipelineFailures.value(cacheKey);
                    ok = false;
                    break;
                }
                const auto cached = effectPipelines.find(cacheKey);
                PipelineHandle pipeline{};
                if (cached != effectPipelines.end())
                {
                    pipeline = cached->second.get();
                }
                else
                {
                    rhi::PipelineDesc desc;
                    desc.blend = rhi::BlendMode::Opaque;
                    desc.targetFormat = rhi::PixelFormat::Rgba8;
                    QString pipelineError;
                    pipeline =
                        device->createPipeline(desc, passPlan.program.program, &pipelineError);
                    if (!pipeline.isValid())
                    {
                        effectPipelineFailures.insert(cacheKey, pipelineError);
                        qCWarning(lcSceneRenderer).noquote()
                            << "跳过 effect" << effect.file << "的 pass：" << pipelineError;
                        ok = false;
                        break;
                    }
                    effectPipelines.emplace(
                        cacheKey, rhi::ScopedHandle<PipelineHandle>(device.get(), pipeline));
                }
                PreparedEffectPass preparedPass;
                preparedPass.plan = passPlan;
                preparedPass.pipeline = pipeline;
                for (qint32 slot = 0; slot < rhi::kMaxTextureSlots; ++slot)
                {
                    const EffectInput& input = passPlan.inputs.at(static_cast<size_t>(slot));
                    if (input.kind != EffectInputKind::Asset)
                    {
                        continue;
                    }
                    for (const QString& candidate : input.assetPaths)
                    {
                        QString assetError;
                        const TextureAsset* asset = loadTexture(candidate, true, &assetError);
                        if (asset != nullptr)
                        {
                            preparedPass.assets[static_cast<size_t>(slot)] = asset;
                            break;
                        }
                    }
                    if (preparedPass.assets[static_cast<size_t>(slot)] == nullptr)
                    {
                        // 纹理缺失不丢弃整个 effect：该槽按默认纹理绘制，但要让日志能查到
                        qCWarning(lcSceneRenderer).noquote()
                            << "effect" << effect.file << "的纹理槽" << slot << "找不到资源："
                            << input.assetPaths.join(QStringLiteral(", "));
                    }
                }
                effectOut.passes.append(preparedPass);
            }
            if (!ok || effectOut.passes.isEmpty())
            {
                continue;
            }
            ++planned;
            effectsAnimated = effectsAnimated || effectOut.usesTime;
            prepared.effects.append(effectOut);
        }
        return true;
    }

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
                       QString* error)
    {
        PooledTarget* pooled = pooledTarget(key, size, error);
        if (pooled == nullptr || !ensureCopyPipeline(error))
        {
            return false;
        }
        const auto found = effectTargets.find(key);
        if (found == effectTargets.end() ||
            !device->beginPass(pooled->target.get(), std::optional<QColor>()))
        {
            setError(error, QStringLiteral("开始 effect 目标 pass 失败"));
            return false;
        }
        const UploadedImage* image = &asset.images.front();
        QRectF uv = imageUv(*image);
        const qsizetype frameIndex = animationFrameIndex(asset.frames, timeMs);
        if (frameIndex >= 0)
        {
            const format::TexFrame& frame = asset.frames.at(frameIndex);
            if (frame.imageId >= 0 && static_cast<size_t>(frame.imageId) < asset.images.size())
            {
                image = &asset.images.at(static_cast<size_t>(frame.imageId));
                uv = frameUv(frame, *image);
            }
        }
        // 内置图层着色器把四边形映射到 NDC ±0.5，并让纹理第 0 行落在 y = -1 一侧
        // （见 `layerProgram()`）；拷贝 pass 要把它铺满整个目标：x 放大 2 倍、y 反向放大 2 倍。
        QMatrix4x4 mvp;
        mvp.scale(2.0F, -2.0F, 1.0F);
        const std::array<float, 4> color{1.0F, 1.0F, 1.0F, 1.0F};
        rhi::DrawCall call;
        call.pipeline = copyPipeline.get();
        call.textures[0] = image->texture.get();
        call.uniformData = QByteArray(copyProgram.uniformBlockBytes, '\0');
        writeUniform(copyProgram, QStringLiteral("g_ModelViewProjectionMatrix"), mvp.constData(),
                     16, &call.uniformData);
        writeUniform(copyProgram, QStringLiteral("g_Color"), color.data(), 4, &call.uniformData);
        const std::array<float, 4> uvRect{static_cast<float>(uv.x()), static_cast<float>(uv.y()),
                                          static_cast<float>(uv.width()),
                                          static_cast<float>(uv.height())};
        writeUniform(copyProgram, QStringLiteral("g_UvRect"), uvRect.data(), 4, &call.uniformData);
        device->draw(call);
        device->endPass();
        return true;
    }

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
                    qreal frameSeconds, LayerDrawInput* out, QString* error)
    {
        // FBO 目标按「effect 序号 + FBO 名」分槽：FBO 名只在声明它的 effect 内有意义，
        // 两个 effect 各声明一个同名 FBO 时必须是两个不同的目标
        QHash<QString, qint32> fboSlots;
        for (qsizetype effectIndex = 0; effectIndex < prepared.effects.size(); ++effectIndex)
        {
            for (const EffectFboPlan& fbo : prepared.effects.at(effectIndex).fbos)
            {
                const QString key = QStringLiteral("%1/%2").arg(effectIndex).arg(fbo.name);
                if (!fboSlots.contains(key))
                {
                    fboSlots.insert(key, static_cast<qint32>(fboSlots.size()));
                }
            }
        }
        qint32 currentSlot = 0;
        if (!drawLayerInto(*prepared.asset, EffectTargetKey{layerIndex, 0}, baseSize, timeMs,
                           error))
        {
            return false;
        }
        TextureHandle currentTexture{};
        QSize currentSize = baseSize;
        {
            const auto found = effectTargets.find(EffectTargetKey{layerIndex, 0});
            if (found == effectTargets.end())
            {
                return false;
            }
            currentTexture = device->targetTexture(found->second.target.get());
        }
        for (qsizetype effectIndex = 0; effectIndex < prepared.effects.size(); ++effectIndex)
        {
            const PreparedEffect& effect = prepared.effects.at(effectIndex);
            const auto fboIndex = [&effect](const QString& name) -> qint32
            {
                for (qsizetype index = 0; index < effect.fbos.size(); ++index)
                {
                    if (effect.fbos.at(index).name == name)
                    {
                        return static_cast<qint32>(index);
                    }
                }
                return -1;
            };
            // FBO 名只在声明它的 effect 内有效，池槽按「effect 序号 + 名字」定位
            const auto fboPoolSlot = [&fboSlots, effectIndex](const QString& name) -> qint32
            {
                return kFboPoolSlotBase +
                       fboSlots.value(QStringLiteral("%1/%2").arg(effectIndex).arg(name));
            };
            // `previous` 在整个 effect 内固定指向进入该 effect 时的链输出
            const TextureHandle effectInputTexture = currentTexture;
            const QSize effectInputSize = currentSize;
            const qint32 effectInputSlot = currentSlot;
            for (const PreparedEffectPass& pass : std::as_const(effect.passes))
            {
                qint32 targetSlot = -1;
                QSize passTargetSize = baseSize;
                if (pass.plan.target.isEmpty())
                {
                    for (qint32 slot = 0; slot < kPingTargetCount; ++slot)
                    {
                        if (slot != currentSlot && slot != effectInputSlot)
                        {
                            targetSlot = slot;
                            break;
                        }
                    }
                    if (targetSlot < 0)
                    {
                        setError(error, QStringLiteral("effect %1（%2）的目标池没有空闲槽")
                                            .arg(effect.id)
                                            .arg(effect.file));
                        return false;
                    }
                }
                else
                {
                    const qint32 index = fboIndex(pass.plan.target);
                    if (index < 0)
                    {
                        continue;
                    }
                    targetSlot = fboPoolSlot(pass.plan.target);
                    passTargetSize = fboSize(baseSize, effect.fbos.at(index).scale);
                }
                PooledTarget* pooled =
                    pooledTarget(EffectTargetKey{layerIndex, targetSlot}, passTargetSize, error);
                if (pooled == nullptr)
                {
                    // pooledTarget() 已经写了具体原因（创建失败或超出目标池字节预算）
                    return false;
                }
                if (!device->beginPass(pooled->target.get(), std::optional<QColor>()))
                {
                    setError(error, QStringLiteral("effect %1（%2）开始 pass 失败")
                                        .arg(effect.id)
                                        .arg(effect.file));
                    return false;
                }
                rhi::DrawCall call;
                call.pipeline = pass.pipeline;
                call.uniformData = pass.plan.baseUniforms;
                writeEffectBuiltins(pass.plan.program, timeMs, frameSeconds, passTargetSize,
                                    &call.uniformData);
                for (qint32 slot = 0; slot < rhi::kMaxTextureSlots; ++slot)
                {
                    const EffectInput& input = pass.plan.inputs.at(static_cast<size_t>(slot));
                    TextureHandle texture{};
                    QSize textureSize;
                    QSize imageSize;
                    switch (input.kind)
                    {
                        case EffectInputKind::Previous:
                            texture = effectInputTexture;
                            textureSize = effectInputSize;
                            break;
                        case EffectInputKind::Current:
                            texture = currentTexture;
                            textureSize = currentSize;
                            break;
                        case EffectInputKind::Asset:
                        {
                            const TextureAsset* asset = pass.assets.at(static_cast<size_t>(slot));
                            if (asset != nullptr && !asset->images.empty())
                            {
                                texture = asset->images.front().texture.get();
                                textureSize = asset->images.front().textureSize;
                                imageSize = asset->images.front().imageSize;
                            }
                            break;
                        }
                        case EffectInputKind::Fbo:
                        {
                            const qint32 boundIndex = fboIndex(input.fbo);
                            if (boundIndex >= 0)
                            {
                                const qint32 boundSlot = fboPoolSlot(input.fbo);
                                const auto found =
                                    effectTargets.find(EffectTargetKey{layerIndex, boundSlot});
                                if (found != effectTargets.end())
                                {
                                    texture = device->targetTexture(found->second.target.get());
                                    textureSize = found->second.size;
                                }
                            }
                            break;
                        }
                        case EffectInputKind::None:
                        default:
                            break;
                    }
                    call.textures[static_cast<size_t>(slot)] = texture;
                    if (texture.isValid() && textureSize.isValid())
                    {
                        writeTextureResolution(pass.plan.program, slot, textureSize, imageSize,
                                               &call.uniformData);
                    }
                }
                device->draw(call);
                device->endPass();
                currentSlot = targetSlot;
                currentSize = passTargetSize;
                const auto found = effectTargets.find(EffectTargetKey{layerIndex, targetSlot});
                if (found != effectTargets.end())
                {
                    currentTexture = device->targetTexture(found->second.target.get());
                }
            }
        }
        if (!currentTexture.isValid())
        {
            return false;
        }
        out->texture = currentTexture;
        out->uv = QRectF(0.0, 0.0, 1.0, 1.0);
        return true;
    }
};

SceneRenderer::SceneRenderer() = default;

SceneRenderer::~SceneRenderer() = default;

SceneRenderer::SceneRenderer(SceneRenderer&& other) noexcept = default;

SceneRenderer& SceneRenderer::operator=(SceneRenderer&& other) noexcept = default;

bool SceneRenderer::open(const SceneSource& source, RenderBackendPreference preference,
                         QString* error)
{
    close();
    auto impl = std::make_unique<Impl>();
    impl->textureLimit = m_textureLimit;
    // 资源读取器负责 scene.pkg 与三种来源的定位；失败原因由它写回 error
    if (!impl->assets.open(source, error))
    {
        return false;
    }

    // 场景主文件名取 project.json 的 file；缺失或不是 json 时用 scene.json
    QString sceneFile = kDefaultSceneFile;
    if (const std::optional<QByteArray> projectBytes =
            impl->assets.readProjectFile(QStringLiteral("project.json")))
    {
        const std::optional<wallpaper::source::WallpaperProject> project =
            wallpaper::source::parseWallpaperProject(*projectBytes, nullptr);
        if (project.has_value() &&
            project->file.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive))
        {
            sceneFile = project->file;
        }
    }
    std::optional<QByteArray> sceneBytes = impl->assets.read(sceneFile);
    if (!sceneBytes.has_value() && sceneFile != kDefaultSceneFile)
    {
        sceneBytes = impl->assets.read(kDefaultSceneFile);
    }
    if (!sceneBytes.has_value())
    {
        setError(error, QStringLiteral("找不到场景文件：%1").arg(sceneFile));
        return false;
    }
    const std::optional<format::SceneDocument> document =
        format::parseSceneDocument(*sceneBytes, error);
    if (!document.has_value())
    {
        return false;
    }

    const Impl* reader = impl.get();
    impl->graph = buildSceneGraph(*document,
                                  [reader](const QString& path)
                                  {
                                      return reader->assets.read(path);
                                  });
    if (impl->graph.layers.isEmpty())
    {
        setError(error, QStringLiteral("场景没有可渲染的图层"));
        return false;
    }
    // cover 投影在宽高比不同时会把场景等比放大后居中裁切：全屏图层的四边形按
    // `构图 × coverScale` 光栅化，比输出帧更大，上限要跟着换算，否则裁切方向上的
    // 采样密度会低于 1:1
    impl->textureLimit = coverTextureLimit(QSizeF(impl->graph.sceneSize), impl->textureLimit);

    QString deviceError;
    impl->device = rhi::createPreferredRenderDevice(preference, &deviceError);
    if (!impl->device)
    {
        setError(error, QStringLiteral("渲染设备不可用：%1").arg(deviceError));
        return false;
    }

    for (const SceneLayer& layer : std::as_const(impl->graph.layers))
    {
        QString textureError;
        const TextureAsset* asset = impl->loadTexture(layer.texturePath, false, &textureError);
        if (asset == nullptr)
        {
            qCWarning(lcSceneRenderer).noquote()
                << "跳过图层" << layer.objectId << layer.name << "：" << textureError;
            continue;
        }
        if (!impl->pipelineFor(layer.blend, rhi::PixelFormat::Rgba8, &textureError).isValid())
        {
            setError(error, QStringLiteral("图层管线创建失败：%1").arg(textureError));
            return false;
        }
        PreparedLayer prepared;
        prepared.layer = layer;
        prepared.asset = asset;
        if (prepared.layer.size.isEmpty())
        {
            // 用声明尺寸而不是解码尺寸：缩小解码过的图层在场景里仍是原来的大小
            prepared.layer.size = QSizeF(asset->images.front().declaredSize);
        }
        impl->animated = impl->animated || !asset->frames.isEmpty();
        if (prepared.layer.particle != nullptr)
        {
            const quint32 seed = static_cast<quint32>(prepared.layer.objectId);
            auto runtime = std::make_unique<ParticleRuntime>(ParticleRuntime{
                ParticleSystem(*prepared.layer.particle, prepared.layer.particleInstance, seed),
                prepared.layer.particle, prepared.layer.particleInstance, seed,
                rhi::ScopedHandle<rhi::BufferHandle>{}, 0, 0});
            runtime->prewarmSteps = runtime->system.steps();
            if (!runtime->system.usesSpriteRenderer())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子图层只支持 sprite 渲染器，跳过：" << prepared.layer.objectId << "："
                    << prepared.layer.name;
                continue;
            }
            if (runtime->system.truncated())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子数超过模拟上限，只画前" << runtime->system.maxCount() << "个："
                    << prepared.layer.objectId;
            }
            for (const QString& name : runtime->system.unsupported())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子系统有未实现的名字，按已实现部分绘制：" << name << "（图层"
                    << prepared.layer.objectId << "）";
            }
            // 顶点缓冲按上限预分配：每个粒子 6 个顶点，之后每帧只 updateBuffer 不重建
            const qint32 capacityVertices = qMax(6, runtime->system.maxCount() * 6);
            const QByteArray zeros(capacityVertices * rhi::kParticleVertexBytes, '\0');
            const rhi::BufferHandle handle = impl->device->createBuffer(
                rhi::BufferKind::Vertex, zeros, rhi::kParticleVertexBytes, &textureError);
            if (!handle.isValid())
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子顶点缓冲创建失败，跳过图层：" << prepared.layer.objectId << "："
                    << textureError;
                continue;
            }
            runtime->vertices = rhi::ScopedHandle<rhi::BufferHandle>(impl->device.get(), handle);
            if (runtime->system.animated())
            {
                // 粒子会动：场景要持续出帧
                impl->animated = true;
            }
            prepared.particle = runtime.get();
            impl->particleRuntimes.push_back(std::move(runtime));
        }
        if (prepared.layer.puppet != nullptr)
        {
            const qsizetype boneCount = prepared.layer.puppet->bones.size();
            if (prepared.layer.hasEffects)
            {
                // effect 链按整张纹理工作，网格图层不参与 effect：这类图层按静态贴图绘制
                qCWarning(lcSceneRenderer).noquote() << "puppet 图层" << prepared.layer.objectId
                                                     << "同时挂了 effect，按静态贴图绘制";
            }
            else if (boneCount > kMaxMeshBones)
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "puppet 骨骼数超过着色器容量（" << boneCount << " > " << kMaxMeshBones
                    << "），按静态贴图绘制";
            }
            else
            {
                prepared.mesh = impl->meshFor(*prepared.layer.puppet, &textureError);
                if (prepared.mesh == nullptr)
                {
                    qCWarning(lcSceneRenderer).noquote()
                        << "puppet 网格上传失败，按静态贴图绘制：" << prepared.layer.objectId
                        << "：" << textureError;
                }
                else if (puppetLayersAnimate(*prepared.layer.puppet,
                                             prepared.layer.animationLayers))
                {
                    // 图层真的会动：场景要持续出帧，不能按静态场景只出一帧
                    impl->animated = true;
                }
            }
        }
        if (!impl->prepareEffects(prepared, &textureError))
        {
            setError(error, QStringLiteral("图层 effect 准备失败：%1").arg(textureError));
            return false;
        }
        impl->layers.push_back(std::move(prepared));
    }
    impl->animated = impl->animated || impl->effectsAnimated;
    if (impl->layers.empty())
    {
        setError(error, QStringLiteral("场景的图层纹理全部无法加载"));
        return false;
    }

    impl->sceneSize = impl->graph.sceneSize;
    if (impl->sceneSize.isEmpty())
    {
        impl->sceneSize = impl->layers.front().layer.size.toSize();
    }
    if (impl->sceneSize.isEmpty())
    {
        setError(error, QStringLiteral("无法确定场景构图尺寸"));
        return false;
    }
    qCInfo(lcSceneRenderer).noquote()
        << "场景已打开：" << impl->layers.size() << "个图层，跳过" << impl->graph.skipped.size()
        << "个对象，构图" << impl->sceneSize << "，后端" << impl->device->description();
    // puppet 统计：有多少图层走了网格绘制、多少个退回静态贴图（退回原因已在上面逐条记过）
    qsizetype puppetLayers = 0;
    qsizetype meshLayers = 0;
    for (const PreparedLayer& prepared : impl->layers)
    {
        if (prepared.layer.puppet != nullptr)
        {
            ++puppetLayers;
        }
        if (prepared.mesh != nullptr)
        {
            ++meshLayers;
        }
    }
    if (puppetLayers > 0)
    {
        qCInfo(lcSceneRenderer).noquote()
            << "puppet 图层" << puppetLayers << "个，其中网格绘制" << meshLayers << "个";
    }
    m_impl = std::move(impl);
    return true;
}

void SceneRenderer::setTextureSizeLimit(QSize limit)
{
    m_textureLimit = limit;
}

bool SceneRenderer::prepareExternalTargets(const QList<void*>& sharedHandles, QSize frameSize,
                                           QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("场景未打开"));
        return false;
    }
    if (sharedHandles.isEmpty() || frameSize.isEmpty())
    {
        setError(error, QStringLiteral("外部目标参数为空"));
        return false;
    }
    Impl& impl = *m_impl;
    // 重建前先释放上一批目标：句柄随环重建失效，旧目标不再有用
    for (const rhi::TargetHandle target : std::as_const(impl.externalTargets))
    {
        impl.device->destroy(target);
    }
    impl.externalTargets.clear();
    impl.externalSize = frameSize;
    for (void* handle : sharedHandles)
    {
        QString importError;
        const rhi::TargetHandle target = impl.device->createImportedTarget(
            frameSize, rhi::PixelFormat::Bgra8, handle, &importError);
        if (!target.isValid())
        {
            for (const rhi::TargetHandle created : std::as_const(impl.externalTargets))
            {
                impl.device->destroy(created);
            }
            impl.externalTargets.clear();
            setError(error, QStringLiteral("共享纹理导入失败：%1").arg(importError));
            return false;
        }
        impl.externalTargets.append(target);
    }
    return true;
}

bool SceneRenderer::hasExternalTargets() const
{
    return m_impl != nullptr && !m_impl->externalTargets.isEmpty();
}

bool SceneRenderer::renderToExternal(qint32 index, qint64 timeMs, QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("场景未打开"));
        return false;
    }
    Impl& impl = *m_impl;
    if (index < 0 || index >= static_cast<qint32>(impl.externalTargets.size()))
    {
        setError(error, QStringLiteral("外部目标下标越界：%1").arg(index));
        return false;
    }
    return renderFrame(impl.externalTargets.at(index), impl.externalSize, rhi::PixelFormat::Bgra8,
                       timeMs, nullptr, error);
}

void SceneRenderer::close()
{
    m_impl.reset();
}

bool SceneRenderer::isOpen() const
{
    return m_impl != nullptr;
}

std::optional<RenderBackendKind> SceneRenderer::backend() const
{
    if (!m_impl)
    {
        return std::nullopt;
    }
    return m_impl->device->kind();
}

bool SceneRenderer::isAnimated() const
{
    return m_impl != nullptr && m_impl->animated;
}

QSize SceneRenderer::sceneSize() const
{
    return m_impl ? m_impl->sceneSize : QSize();
}

std::optional<QImage> SceneRenderer::render(const QSize& targetSize, qint64 timeMs, QString* error)
{
    if (!m_impl)
    {
        setError(error, QStringLiteral("场景未打开"));
        return std::nullopt;
    }
    if (targetSize.isEmpty() ||
        static_cast<qint64>(targetSize.width()) * targetSize.height() > kMaxBackdropFramePixels ||
        !rhi::validateRenderTarget(targetSize, rhi::PixelFormat::Rgba8, nullptr))
    {
        setError(
            error,
            QStringLiteral("输出尺寸非法：%1x%2").arg(targetSize.width()).arg(targetSize.height()));
        return std::nullopt;
    }
    Impl& impl = *m_impl;
    rhi::RenderDevice& device = *impl.device;
    if (!impl.target.isValid() || impl.targetSize != targetSize)
    {
        impl.target.reset();
        impl.target = rhi::ScopedHandle<TargetHandle>(
            &device, device.createRenderTarget(targetSize, rhi::PixelFormat::Rgba8, error));
        if (!impl.target.isValid())
        {
            return std::nullopt;
        }
        impl.targetSize = targetSize;
    }
    QImage frame;
    if (!renderFrame(impl.target.get(), targetSize, rhi::PixelFormat::Rgba8, timeMs, &frame, error))
    {
        return std::nullopt;
    }
    return frame;
}

bool SceneRenderer::renderFrame(rhi::TargetHandle output, QSize outputSize,
                                rhi::PixelFormat outputFormat, qint64 timeMs, QImage* out,
                                QString* error)
{
    Impl& impl = *m_impl;
    rhi::RenderDevice& device = *impl.device;
    // clearEnabled 为 false 时不清屏（`beginPass` 收到空 optional 即跳过清屏）
    const std::optional<QColor> clear =
        impl.graph.clearEnabled ? std::optional<QColor>(impl.graph.clearColor) : std::nullopt;
    // g_Frametime 用实际帧间隔：时间可以往回跳（播放器 seek），结果钳到 1 ms..500 ms
    const qreal frameSeconds =
        impl.lastFrameTimeMs >= 0
            ? qBound(0.001, static_cast<qreal>(timeMs - impl.lastFrameTimeMs) / 1000.0, 0.5)
            : 1.0 / 30.0;
    impl.lastFrameTimeMs = timeMs;
    // effect 链要各自开 pass，必须在主目标 pass 之外先跑完，结果留到主 pass 里贴图
    QHash<qsizetype, LayerDrawInput> effectInputs;
    for (size_t layerIndex = 0; layerIndex < impl.layers.size(); ++layerIndex)
    {
        const PreparedLayer& prepared = impl.layers.at(static_cast<size_t>(layerIndex));
        if (prepared.effects.isEmpty())
        {
            continue;
        }
        LayerDrawInput input;
        if (!impl.runEffects(static_cast<qint32>(layerIndex), prepared,
                             effectTargetSize(prepared.layer.size), timeMs, frameSeconds, &input,
                             error))
        {
            // 运行期失败只影响该图层的 effect：这一帧按基础纹理绘制，不丢掉整帧
            qCWarning(lcSceneRenderer).noquote()
                << "图层" << prepared.layer.objectId << "的 effect 链执行失败，按基础纹理绘制："
                << (error != nullptr ? *error : QString());
            continue;
        }
        effectInputs.insert(layerIndex, input);
    }
    if (!device.beginPass(output, clear))
    {
        setError(error, QStringLiteral("开始渲染 pass 失败"));
        return false;
    }
    const QMatrix4x4 projection = coverProjection(QSizeF(impl.sceneSize), outputSize);
    for (size_t layerIndex = 0; layerIndex < impl.layers.size(); ++layerIndex)
    {
        const PreparedLayer& prepared = impl.layers.at(static_cast<size_t>(layerIndex));
        const SceneLayer& layer = prepared.layer;
        const TextureAsset& asset = *prepared.asset;
        const qint32 key = static_cast<qint32>(layer.blend);
        if (prepared.particle != nullptr)
        {
            // 粒子图层：按绝对步数推进模拟 → 生成四边形顶点 → 更新缓冲 → 按顶点缓冲绘制
            ParticleRuntime& runtime = *prepared.particle;
            // 目标步数只由场景时间决定：时间回退就重建后重放到同一总步数，正序推进只补差额，
            // 两条路径执行的步序列完全相同，同一 timeMs 的渲染结果逐像素一致
            constexpr qreal kParticleStepsPerSecond = 60.0;
            // 目标步数不设上限（否则播到某一刻就再也不推进）；只把「单次补步」夹到 10 秒，
            // 时间跳得再远也不一次补几千步
            constexpr qint32 kMaxCatchUpSteps = 600;
            const qint64 elapsedSteps = static_cast<qint64>(
                static_cast<qreal>(qMax<qint64>(0, timeMs)) * (kParticleStepsPerSecond / 1000.0));
            const qint64 wantedSteps = static_cast<qint64>(runtime.prewarmSteps) + elapsedSteps;
            if (wantedSteps < runtime.system.steps())
            {
                runtime.system = ParticleSystem(*runtime.preset, runtime.instance, runtime.seed);
            }
            const qint64 pending = wantedSteps - runtime.system.steps();
            if (pending > 0)
            {
                runtime.system.advanceSteps(
                    static_cast<qint32>(qMin<qint64>(kMaxCatchUpSteps, pending)));
            }
            // WE 的 `animationmode`：`randomframe` 时每个粒子固定显示出生时随机选的一帧
            // （官方文档：Random frame 模式下每个粒子只显示一帧），`sequence` 才按年龄播放
            const bool randomFrame = runtime.preset != nullptr &&
                                     runtime.preset->animationMode.compare(
                                         QLatin1String("randomframe"), Qt::CaseInsensitive) == 0;
            QByteArray vertices;
            vertices.reserve(runtime.system.particles().size() * 6 * rhi::kParticleVertexBytes);
            for (const ParticleState& particle : runtime.system.particles())
            {
                appendParticleQuad(
                    &vertices, particle, layer.spriteFrames, layer.spriteFrameSize,
                    asset.images.front().textureSize, asset.images.front().imageSize,
                    runtime.preset != nullptr ? runtime.preset->sequenceMultiplier : 1.0,
                    randomFrame, layer.color, layer.alpha);
            }
            runtime.vertexCount = static_cast<qint32>(vertices.size() / rhi::kParticleVertexBytes);
            if (vertices.isEmpty())
            {
                continue;
            }
            const rhi::PipelineHandle pipeline =
                impl.pipelineForParticle(layer.blend, outputFormat, error);
            if (!pipeline.isValid())
            {
                device.endPass();
                return false;
            }
            if (!impl.device->updateBuffer(runtime.vertices.get(), vertices, error))
            {
                qCWarning(lcSceneRenderer).noquote()
                    << "粒子顶点更新失败，跳过本帧：" << layer.objectId << "："
                    << (error != nullptr ? *error : QStringLiteral("未知原因"));
                continue;
            }
            const rhi::ShaderProgram& program = impl.particlePrograms[key];
            rhi::DrawCall call;
            call.pipeline = pipeline;
            call.textures[0] = asset.images.front().texture.get();
            call.uniformData = QByteArray(program.uniformBlockBytes, '\0');
            const QMatrix4x4 mvp = projection * layer.transform;
            writeUniform(program, QStringLiteral("g_ModelViewProjectionMatrix"), mvp.constData(),
                         16, &call.uniformData);
            call.vertexBuffer = runtime.vertices.get();
            call.indexCount = 0;
            call.vertexCount = runtime.vertexCount;
            device.draw(call);
            continue;
        }
        // puppet 图层走网格绘制（顶点缓冲），其余按顶点着色器生成的四边形绘制
        const bool mesh = prepared.mesh != nullptr;
        const rhi::ShaderProgram& program = mesh ? impl.meshPrograms[key] : impl.programs[key];
        // 主 pass 的管线随输出格式变化：共享纹理（Bgra8）与内部目标（Rgba8）各一套
        const rhi::PipelineHandle pipeline =
            mesh ? impl.pipelineForMesh(layer.blend, outputFormat, error)
                 : impl.pipelineFor(layer.blend, outputFormat, error);
        if (!pipeline.isValid())
        {
            device.endPass();
            return false;
        }

        // 有 effect 的图层用预先算好的链输出贴图；其余直接贴基础纹理
        LayerDrawInput input;
        if (effectInputs.contains(layerIndex))
        {
            input = effectInputs.value(layerIndex);
        }
        else
        {
            // 静态纹理取有效区域；GIF 取当前帧的子矩形
            const UploadedImage* image = &asset.images.front();
            QRectF uv = imageUv(*image);
            const qsizetype frameIndex = animationFrameIndex(asset.frames, timeMs);
            if (frameIndex >= 0)
            {
                const format::TexFrame& frame = asset.frames.at(frameIndex);
                if (frame.imageId >= 0 && static_cast<size_t>(frame.imageId) < asset.images.size())
                {
                    image = &asset.images.at(static_cast<size_t>(frame.imageId));
                    uv = frameUv(frame, *image);
                }
            }
            input.texture = image->texture.get();
            input.uv = uv;
        }
        const QRectF& uv = input.uv;

        QMatrix4x4 mvp = projection * layer.transform;
        if (!mesh)
        {
            // 四边形顶点在 [-0.5,0.5] 的单位空间，按图层尺寸放大；网格顶点本身就是模型像素坐标
            mvp.scale(static_cast<float>(layer.size.width()),
                      static_cast<float>(layer.size.height()), 1.0F);
        }
        const std::array<float, 4> color{
            static_cast<float>(layer.color.redF()), static_cast<float>(layer.color.greenF()),
            static_cast<float>(layer.color.blueF()), static_cast<float>(layer.alpha)};
        const std::array<float, 4> uvRect{static_cast<float>(uv.x()), static_cast<float>(uv.y()),
                                          static_cast<float>(uv.width()),
                                          static_cast<float>(uv.height())};

        rhi::DrawCall call;
        call.pipeline = pipeline;
        call.textures[0] = input.texture;
        call.uniformData = QByteArray(program.uniformBlockBytes, '\0');
        // QMatrix4x4 按列主序存放，与 GLSL std140 的 mat4 默认布局一致
        writeUniform(program, QStringLiteral("g_ModelViewProjectionMatrix"), mvp.constData(), 16,
                     &call.uniformData);
        writeUniform(program, QStringLiteral("g_Color"), color.data(), 4, &call.uniformData);
        writeUniform(program, QStringLiteral("g_UvRect"), uvRect.data(), 4, &call.uniformData);
        if (mesh)
        {
            call.vertexBuffer = prepared.mesh->vertices.get();
            call.indexBuffer = prepared.mesh->indices.get();
            call.indexCount = prepared.mesh->indexCount;
            // 骨骼蒙皮：按动画层求每骨蒙皮矩阵，写进 uniform 块的 g_Bones（列主序 mat4 数组）。
            // 图层没有动画层时蒙皮矩阵等于单位阵，顶点保持 rest 姿势。
            if (prepared.layer.puppet != nullptr && !prepared.layer.puppet->bones.isEmpty())
            {
                const QList<QMatrix4x4> skins =
                    puppetSkinMatrices(*prepared.layer.puppet, prepared.layer.animationLayers,
                                       static_cast<qreal>(timeMs), prepared.mesh->restInverse);
                const qint32 boneCount = static_cast<qint32>(
                    qMin<qsizetype>(skins.size(), static_cast<qsizetype>(kMaxMeshBones)));
                QByteArray bones(static_cast<qsizetype>(boneCount) * 64, '\0');
                for (qint32 bone = 0; bone < boneCount; ++bone)
                {
                    std::memcpy(bones.data() + static_cast<qsizetype>(bone) * 64,
                                skins.at(bone).constData(), 64);
                }
                writeUniform(program, QStringLiteral("g_Bones"),
                             reinterpret_cast<const float*>(bones.constData()), boneCount * 16,
                             &call.uniformData);
            }
        }
        device.draw(call);
    }
    device.endPass();

    if (out == nullptr)
    {
        // 直出路径：提交并等待 GPU 写完，由消费端读取共享纹理
        return device.flush(error);
    }
    QImage image;
    if (!device.readback(output, &image, error))
    {
        return false;
    }
    *out = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    return true;
}
}  // namespace my_dock::wallpaper::scene