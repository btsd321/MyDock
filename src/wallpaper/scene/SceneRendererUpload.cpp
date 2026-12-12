/**
 * @file   SceneRendererUpload.cpp
 * @brief  SceneRenderer::Impl 的实现（纹理与网格）。
 *
 * @note 与 `SceneRenderer.cpp` 同属场景渲染器实现，按职责分文件而非按 TU 切类：`Impl` 的设备、
 *       缓存与效果链状态被这几条路径共享，抽成多个类会把同一份状态复制多份。
 *       纹理上传本身没有状态，已抽到 `SceneTextureUploader`；这里只留「同一路径只上传一次」
 *       的资源去重与网格上传。
 */
#include "wallpaper/scene/SceneRendererImpl.hpp"

namespace my_dock::wallpaper::scene
{
using namespace detail;

const TextureAsset* SceneRenderer::Impl::loadTexture(const QString& path, bool effectInput,
                                                     QString* error)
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
        UploadedImage uploaded =
            image.encodedImage.isEmpty()
                ? uploader.uploadRaw(*tex, image.mips, options, error)
                : uploader.uploadEncoded(image.encodedImage, options, limit, error);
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

const MeshBuffers* SceneRenderer::Impl::meshFor(const format::MdlFile& model, QString* error)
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
        const float uv[2] = {static_cast<float>(vertex.uv.x()), static_cast<float>(vertex.uv.y())};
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
        device.get(),
        device->createBuffer(rhi::BufferKind::Vertex, vertices, rhi::kSkinnedVertexBytes, error));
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
}  // namespace my_dock::wallpaper::scene
