/**
 * @file   tst_scenerenderer.cpp
 * @brief  SceneRenderer 单测：合成最小场景（内存拼 pkg /
 * 松散目录）渲染并按容差比对，另含真实样本用例。
 *
 * @details
 * - 合成场景的 scene.json、模型、材质与 TEX 都在用例里拼出来（TEX / PKG 字节见
 * `FormatTestBytes.hpp`）， 写进临时目录后交给渲染器；
 * - 没有 Vulkan 设备时渲染相关用例 QSKIP，打开失败路径不依赖设备照常执行；
 * - 真实样本用例读环境变量 `MYDOCK_WE_SAMPLE_PKG`（scene.pkg 路径）与 `MYDOCK_WE_ASSETS`
 *   （WE 内置 assets 目录，可选），渲染 2560×1440 并把 PNG 写到临时目录；未设置时 QSKIP。
 */
#include <QByteArray>
#include <QColor>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <array>
#include <optional>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "FormatTestBytes.hpp"
#include "MdlTestBytes.hpp"
#include "wallpaper/common/render/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/common/types/RenderBackend.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"
#include "wallpaper/format/ParticleDocument.hpp"
#include "wallpaper/format/PkgArchive.hpp"
#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/scene/ParticleSystem.hpp"
#include "wallpaper/scene/SceneGraph.hpp"
#include "wallpaper/scene/SceneRenderer.hpp"

using my_dock::wallpaper::RenderBackendKind;
using my_dock::wallpaper::RenderBackendPreference;
using my_dock::wallpaper::SceneSource;
using my_dock::wallpaper::format::parseSceneDocument;
using my_dock::wallpaper::format::PkgArchive;
using my_dock::wallpaper::format::SceneDocument;
using my_dock::wallpaper::format::testing::ByteWriter;
using my_dock::wallpaper::format::testing::makeMdlBytes;
using my_dock::wallpaper::format::testing::makePkg;
using my_dock::wallpaper::format::testing::makeTex;
using my_dock::wallpaper::format::testing::MdlSpec;
using my_dock::wallpaper::format::testing::MipSpec;
using my_dock::wallpaper::format::testing::PkgFile;
using my_dock::wallpaper::format::testing::TexSpec;
using my_dock::wallpaper::scene::AssetReader;
using my_dock::wallpaper::scene::buildSceneGraph;
using my_dock::wallpaper::scene::ParticleState;
using my_dock::wallpaper::scene::ParticleSystem;
using my_dock::wallpaper::scene::SceneGraph;
using my_dock::wallpaper::scene::SceneLayer;
using my_dock::wallpaper::scene::SceneRenderer;

namespace
{
/// 像素比对容差（8 位通道）。
constexpr qint32 kTolerance = 4;

/// TEX 像素格式字段：RGBA8888 / DXT1 / R8。
constexpr qint32 kTexRgba = 0;
constexpr qint32 kTexDxt1 = 7;
constexpr qint32 kTexR8 = 9;

/// TEXI 的 GIF 标志位。
constexpr quint32 kTexGifFlag = 0x4U;

/**
 * @brief 判断像素与期望颜色是否在容差内相等。
 * @param actual 实际像素（ARGB32 预乘）。
 * @param expected 期望颜色（不透明时预乘与非预乘相同）。
 * @return 四个通道差的绝对值都不超过 kTolerance 时返回 true。
 */
bool isNearColor(QRgb actual, const QColor& expected)
{
    return qAbs(qRed(actual) - expected.red()) <= kTolerance &&
           qAbs(qGreen(actual) - expected.green()) <= kTolerance &&
           qAbs(qBlue(actual) - expected.blue()) <= kTolerance &&
           qAbs(qAlpha(actual) - expected.alpha()) <= kTolerance;
}

/**
 * @brief 像素的文字描述（失败信息用）。
 * @param pixel 像素。
 * @return `r,g,b,a`。
 */
QString describe(QRgb pixel)
{
    return QStringLiteral("%1,%2,%3,%4")
        .arg(qRed(pixel))
        .arg(qGreen(pixel))
        .arg(qBlue(pixel))
        .arg(qAlpha(pixel));
}

/**
 * @brief 生成纯色 RGBA8 像素。
 * @param width 宽。
 * @param height 高。
 * @param color 颜色。
 * @return 紧密排列的像素字节。
 */
QByteArray solidRgba(qint32 width, qint32 height, const QColor& color)
{
    QByteArray bytes;
    for (qint32 index = 0; index < width * height; ++index)
    {
        bytes.append(static_cast<char>(color.red()));
        bytes.append(static_cast<char>(color.green()));
        bytes.append(static_cast<char>(color.blue()));
        bytes.append(static_cast<char>(color.alpha()));
    }
    return bytes;
}

/**
 * @brief 拼一张未压缩 RGBA8888 TEX（单级 mip）。
 * @param pixels 像素字节。
 * @param size 纹理尺寸。
 * @param imageSize 有效图像尺寸。
 * @return TEX 字节。
 */
QByteArray rgbaTex(const QByteArray& pixels, QSize size, QSize imageSize)
{
    TexSpec spec;
    spec.format = kTexRgba;
    spec.textureWidth = size.width();
    spec.textureHeight = size.height();
    spec.imageWidth = imageSize.width();
    spec.imageHeight = imageSize.height();
    MipSpec mip;
    mip.width = size.width();
    mip.height = size.height();
    mip.pixels = pixels;
    return makeTex(spec, {mip});
}

/**
 * @brief 模型 json。
 * @param name 资源名（材质 `materials/<name>.json`）。
 * @return 字节。
 */
QByteArray modelJson(const QString& name)
{
    return QStringLiteral(R"({"material":"materials/%1.json"})").arg(name).toUtf8();
}

/**
 * @brief 带 puppet 引用的模型 json。
 * @param name 资源名。
 * @param puppetPath puppet 模型的包内路径。
 * @return 字节。
 */
QByteArray modelJsonWithPuppet(const QString& name, const QString& puppetPath)
{
    return QStringLiteral(R"({"material":"materials/%1.json","puppet":"%2"})")
        .arg(name, puppetPath)
        .toUtf8();
}

/**
 * @brief 2×2 四色棋盘像素（左上红、右上黄、左下蓝、右下绿）。
 * @return RGBA 字节；四个角颜色不同，用来暴露 uv 或 y 方向翻转。
 */
QByteArray checkerRgba()
{
    const std::array<QColor, 4> colors{QColor(255, 0, 0), QColor(255, 255, 0), QColor(0, 0, 255),
                                       QColor(0, 255, 0)};
    QByteArray bytes;
    for (const QColor& color : colors)
    {
        bytes.append(static_cast<char>(color.red()));
        bytes.append(static_cast<char>(color.green()));
        bytes.append(static_cast<char>(color.blue()));
        bytes.append(static_cast<char>(color.alpha()));
    }
    return bytes;
}

/**
 * @brief 材质 json（单 pass，纹理槽 0 引用 `materials/<name>.tex`）。
 * @param name 资源名。
 * @param blending 混合模式原文。
 * @return 字节。
 */
QByteArray materialJson(const QString& name, const QString& blending)
{
    return QStringLiteral(
               R"({"passes":[{"shader":"genericimage4","blending":"%2","textures":["%1"]}]})")
        .arg(name, blending)
        .toUtf8();
}

/**
 * @brief scene.json 里的一个 image 对象。
 * @param id 对象 id。
 * @param name 资源名。
 * @param origin 中心点 `"x y z"`。
 * @param size 尺寸 `"w h"`。
 * @param extra 额外字段（以逗号开头的 JSON 片段，可为空）。
 * @return JSON 文本。
 */
QString imageObject(qint32 id, const QString& name, const QString& origin, const QString& size,
                    const QString& extra = QString())
{
    return QStringLiteral(
               R"({"id":%1,"name":"%2","image":"models/%2.json","origin":"%3","size":"%4"%5})")
        .arg(id)
        .arg(name, origin, size, extra);
}

/**
 * @brief 拼 scene.json。
 * @param width 正交投影宽。
 * @param height 正交投影高。
 * @param objects 对象 JSON 文本。
 * @return 字节。
 */
QByteArray sceneJson(qint32 width, qint32 height, const QStringList& objects)
{
    return QStringLiteral(R"({"camera":{"center":"0 0 -1","eye":"0 0 0","up":"0 1 0"},)"
                          R"("general":{"clearcolor":"0 0 0","clearenabled":true,)"
                          R"("orthogonalprojection":{"width":%1,"height":%2}},"objects":[%3]})")
        .arg(width)
        .arg(height)
        .arg(objects.join(QLatin1Char(',')))
        .toUtf8();
}

/**
 * @brief 把文件写进目录（自动建子目录）。
 * @param root 根目录。
 * @param path 相对路径。
 * @param bytes 内容。
 * @return 成功返回 true。
 */
bool writeFile(const QString& root, const QString& path, const QByteArray& bytes)
{
    const QString full = QDir(root).filePath(path);
    if (!QDir().mkpath(QFileInfo(full).absolutePath()))
    {
        return false;
    }
    QFile file(full);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

/**
 * @brief effect 的材质 json。
 * @param shader 着色器名。
 * @return 字节。
 */
QByteArray effectMaterial(const QString& shader)
{
    return QStringLiteral(R"({"passes":[{"shader":"%1"}]})").arg(shader).toUtf8();
}

/**
 * @brief effect 的顶点着色器：把全屏四边形交给顶点属性。
 * @return 源码。
 */
QByteArray effectVertexShader()
{
    return QByteArrayLiteral(
        "attribute vec2 a_Position;\n"
        "attribute vec2 a_TexCoord;\n"
        "varying vec2 v_TexCoord;\n"
        "void main()\n"
        "{\n"
        "    gl_Position = vec4(a_Position, 0.0, 1.0);\n"
        "    v_TexCoord = a_TexCoord;\n"
        "}\n");
}

/**
 * @brief 生成 effect.json。
 * @param passes pass 数组的 JSON 文本。
 * @param fbos FBO 数组的 JSON 文本，可为空。
 * @return 字节。
 */
QByteArray effectDocument(const QByteArray& passes, const QByteArray& fbos = QByteArray())
{
    return QByteArrayLiteral("{\"name\":\"test\",\"passes\":[") + passes +
           QByteArrayLiteral("],\"fbos\":[") + fbos + QByteArrayLiteral("]}");
}

/**
 * @brief 生成 effect 的一个 pass。
 * @param material 材质 json 路径。
 * @param bind `bind` 数组的 JSON 文本，可为空。
 * @param target 输出目标的 FBO 名，可为空。
 * @return JSON 文本。
 */
QByteArray effectPass(const QString& material, const QByteArray& bind = QByteArray(),
                      const QString& target = QString())
{
    QByteArray pass = QByteArrayLiteral("{\"material\":\"") + material.toUtf8() + '"';
    if (!bind.isEmpty())
    {
        pass += QByteArrayLiteral(",\"bind\":[") + bind + ']';
    }
    if (!target.isEmpty())
    {
        pass += QByteArrayLiteral(",\"target\":\"") + target.toUtf8() + '"';
    }
    pass += '}';
    return pass;
}

/**
 * @brief 场景对象上挂的 effect 数组字段。
 * @param entries effect 条目（`{"id":…,"file":…}` 的 JSON 文本）。
 * @return 以逗号开头的 JSON 片段。
 */
QString effectAttachment(const QStringList& entries)
{
    return QStringLiteral(R"(,"effects":[%1])").arg(entries.join(QLatin1Char(',')));
}

/**
 * @brief 一个 effect 条目。
 * @param id effect id。
 * @param file effect.json 的包内路径。
 * @return JSON 文本。
 */
QString effectEntry(qint32 id, const QString& file)
{
    return QStringLiteral(R"({"id":%1,"file":"%2"})").arg(id).arg(file);
}

/**
 * @brief 判断图像是不是纯色。
 * @param image 图像。
 * @return 每隔若干像素采样，全部相同时返回 true。
 */
bool isUniform(const QImage& image)
{
    const QRgb first = image.pixel(0, 0);
    const qint32 stepX = qMax(1, image.width() / 64);
    const qint32 stepY = qMax(1, image.height() / 64);
    for (qint32 y = 0; y < image.height(); y += stepY)
    {
        for (qint32 x = 0; x < image.width(); x += stepX)
        {
            if (image.pixel(x, y) != first)
            {
                return false;
            }
        }
    }
    return true;
}

/**
 * @brief 一条 D3D11 BGRA8 NT 共享纹理及其读回通道。
 * @note 直出路径的消费端（dock）就是这样拿纹理的：共享 NT 句柄交给 Vulkan 导入渲染，
 *       D3D11 侧再拷进 staging 读回。NT 句柄共享的纹理必须同时带 keyed mutex（D3D11 的
 *       要求），创建后先 `ReleaseSync(0)` 把槽空出来，读回时再取所有权 —— 与
 *       `BackdropTextureRing` 的用法一致。
 */
struct SharedBgraTexture
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;          ///< D3D11 设备
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;  ///< 设备上下文
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;      ///< 共享纹理
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;        ///< 纹理的 keyed mutex
    HANDLE handle{nullptr};                               ///< NT 共享句柄

    /// @brief 句柄随对象释放。
    ~SharedBgraTexture()
    {
        if (handle != nullptr)
        {
            CloseHandle(handle);
        }
    }

    /**
     * @brief 建 D3D11 设备与共享纹理并导出 NT 句柄。
     * @param size 纹理尺寸。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；没有 D3D11 设备或导出句柄失败返回 false。
     */
    bool create(QSize size, QString* error)
    {
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        const HRESULT created = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
            ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, &context);
        if (FAILED(created))
        {
            if (error != nullptr)
            {
                *error =
                    QStringLiteral("D3D11CreateDevice 失败：%1").arg(static_cast<quint32>(created));
            }
            return false;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(size.width());
        desc.Height = static_cast<UINT>(size.height());
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags =
            D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        const HRESULT textureResult = device->CreateTexture2D(&desc, nullptr, &texture);
        if (FAILED(textureResult))
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("CreateTexture2D 失败：%1")
                             .arg(static_cast<quint32>(textureResult));
            }
            return false;
        }
        Microsoft::WRL::ComPtr<IDXGIResource1> resource;
        if (FAILED(texture.As(&resource)))
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("ID3D11Texture2D 不能转 IDXGIResource1");
            }
            return false;
        }
        const HRESULT shared = resource->CreateSharedHandle(
            nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle);
        if (FAILED(shared))
        {
            if (error != nullptr)
            {
                *error =
                    QStringLiteral("CreateSharedHandle 失败：%1").arg(static_cast<quint32>(shared));
            }
            return false;
        }
        if (FAILED(texture.As(&mutex)) || mutex == nullptr)
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("ID3D11Texture2D 不能转 IDXGIKeyedMutex");
            }
            return false;
        }
        // 创建者默认持有 key 0：先释放，写入方（Vulkan）与读回方才有机会取到所有权
        mutex->ReleaseSync(0);
        return true;
    }

    /**
     * @brief 把纹理拷进 staging 并读回某一像素。
     * @param x 像素 x 坐标。
     * @param y 像素 y 坐标。
     * @param error 失败原因，可为 nullptr。
     * @return BGRA 四通道；读取失败返回全 0。
     */
    std::array<quint8, 4> readPixel(qint32 x, qint32 y, QString* error) const
    {
        D3D11_TEXTURE2D_DESC stagingDesc{};
        texture->GetDesc(&stagingDesc);
        stagingDesc.Usage = D3D11_USAGE_STAGING;
        stagingDesc.BindFlags = 0;
        stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        stagingDesc.MiscFlags = 0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, &staging)))
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("staging 纹理创建失败");
            }
            return {};
        }
        // WAIT_TIMEOUT 是成功码，只能用「是否 S_OK / WAIT_ABANDONED」判断拿没拿到锁
        const HRESULT acquired = mutex->AcquireSync(0, 2000);
        if (acquired != S_OK && acquired != WAIT_ABANDONED)
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("AcquireSync 失败：%1").arg(static_cast<quint32>(acquired));
            }
            return {};
        }
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        {
            if (error != nullptr)
            {
                *error = QStringLiteral("staging 读回失败");
            }
            return {};
        }
        const auto* row =
            static_cast<const quint8*>(mapped.pData) + static_cast<qsizetype>(mapped.RowPitch) * y;
        const quint8* pixel = row + static_cast<qsizetype>(x) * 4;
        const std::array<quint8, 4> bgra{pixel[0], pixel[1], pixel[2], pixel[3]};
        context->Unmap(staging.Get(), 0);
        mutex->ReleaseSync(0);
        return bgra;
    }
};
}  // namespace

/**
 * @brief SceneRenderer 单测。
 */
class SceneRendererTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 探测 Vulkan 设备是否可用。
    void initTestCase();

    /// @brief 未打开时各查询与渲染返回空。
    void closed_rendererReportsNothing();

    /// @brief 来源为空、pkg 不存在、没有可渲染图层时打开失败。
    void open_failures();

    /// @brief pkg 场景：图层顺序、半透明混合、输出格式与尺寸。
    void pkg_rendersLayers();

    /// @brief 输出宽高比与场景不同：等比铺满后居中裁切。
    void pkg_coversAndCrops();

    /// @brief 纹理补齐区域不显示：按 imageSize 裁 UV。
    void pkg_cropsPaddedTexture();

    /// @brief 松散目录场景：project.json 指定主文件，BC1 / R8 纹理，跳过粒子对象。
    void looseDirectory_rendersFormats();

    /// @brief GIF 纹理：isAnimated 为 true，按时间切帧。
    void gif_switchesFrames();

    /// @brief effect 无法规划时只跳过该 effect：图层仍按基础纹理绘制，动态判据不变。
    void effect_failure_isSkipped();

    /// @brief effect 链把图层原图铺满中间目标，方向与主 pass 一致。
    void effect_chainCoversFullFrame();

    /// @brief `previous` 指向本 effect 的输入，而不是它自己刚写出的目标。
    void effect_previousIsEffectInput();

    /// @brief `g_TextureNResolution` 按实际绑定的纹理写入。
    void effect_textureResolutionBuiltin();

    /// @brief 不同 effect 的同下标 FBO 是两个独立目标。
    void effect_fboTargetsAreUniquePerName();

    /// @brief 渲染非法尺寸返回空；改变输出尺寸后照常渲染。
    void render_sizeHandling();

    /// @brief 共享纹理直出：Vulkan 渲染进 D3D11 NT 共享纹理，D3D11 读回内容与内部渲染一致。
    void externalTarget_receivesFrame();

    /// @brief 直出 + 骨骼动画：同一块共享纹理在不同场景时间读到不同内容（不回读）。
    void externalTarget_animatesPuppet();

    /// @brief puppet 网格：网格正好覆盖图层矩形时，渲染结果与普通四边形路径逐像素一致。
    void puppetMesh_matchesQuadPath();

    /// @brief puppet 骨骼动画：不同场景时间渲染出不同画面，位移量符合蒙皮矩阵。
    void puppetMesh_animatesWithBones();

    /// @brief 粒子图层：三角形组成的四边形按时间移动，同一时刻重复渲染一致。
    void particleLayer_rendersAndMoves();

    /// @brief 两块骨骼各占一半权重：位移是两骨蒙皮矩阵的加权平均。
    void puppetMesh_weightsTwoBones();

    /// @brief 骨骼数超过着色器容量时退回静态贴图（画面不随时间变化）。
    void puppetMesh_tooManyBonesFallsBackToStatic();

    /// @brief 真实样本：渲染本机 scene.pkg 到 2560×1440，结果写到临时目录。
    void realSample_renders();

    /// @brief 真实样本：挂着时间相关 effect 的场景要判为动态，且 t=0 与 t=2000ms 两帧不同。
    void realSample_animatesWithEffects();

    /// @brief 真实样本：按确认后的判据验证粒子在图（包围盒内 > 10%、整幅 > 2.5%）。
    void realSample_particleCriterion();

    /// @brief 真实样本：扫多个场景时间，最大帧差应出现在动画图层上（记录每个时刻的差异比例）。
    void realSample_animationAcrossTime();

private:
    /**
     * @brief 把文件拼成 pkg 写进临时目录并打开渲染器。
     * @param files 包内文件。
     * @param renderer 渲染器。
     * @return 打开成功返回 true。
     */
    bool openPkg(const QList<PkgFile>& files, SceneRenderer* renderer);

    QTemporaryDir m_dir;      ///< 用例共用的临时目录
    qint32 m_pkgCounter{0};   ///< 已写出的 pkg 个数（文件名用）
    bool m_hasVulkan{false};  ///< 是否有可用的 Vulkan 设备
    QString m_vulkanError;    ///< Vulkan 不可用的原因
};

bool SceneRendererTest::openPkg(const QList<PkgFile>& files, SceneRenderer* renderer)
{
    const QString projectDir = m_dir.filePath(QStringLiteral("pkg%1").arg(++m_pkgCounter));
    if (!QDir().mkpath(projectDir) ||
        !writeFile(projectDir, QStringLiteral("scene.pkg"), makePkg(files)))
    {
        return false;
    }
    SceneSource source;
    source.projectDir = projectDir;
    source.pkgPath = QDir(projectDir).filePath(QStringLiteral("scene.pkg"));
    QString error;
    const bool ok = renderer->open(source, RenderBackendPreference::Auto, &error);
    if (!ok)
    {
        qWarning().noquote() << "打开场景失败：" << error;
    }
    return ok;
}

void SceneRendererTest::initTestCase()
{
    QVERIFY2(m_dir.isValid(), qPrintable(m_dir.errorString()));
    const auto device =
        my_dock::wallpaper::rhi::createRenderDevice(RenderBackendKind::Vulkan, &m_vulkanError);
    m_hasVulkan = device != nullptr;
}

void SceneRendererTest::closed_rendererReportsNothing()
{
    SceneRenderer renderer;
    QVERIFY(!renderer.isOpen());
    QVERIFY(!renderer.backend().has_value());
    QVERIFY(!renderer.isAnimated());
    QVERIFY(renderer.sceneSize().isEmpty());
    QString error;
    QVERIFY(!renderer.render(QSize(4, 4), 0, &error).has_value());
    QVERIFY(!error.isEmpty());
    renderer.close();  // 未打开时 close 为空操作
}

void SceneRendererTest::open_failures()
{
    SceneRenderer renderer;
    QString error;
    QVERIFY(!renderer.open(SceneSource{}, RenderBackendPreference::Auto, &error));
    QVERIFY(!error.isEmpty());

    SceneSource missing;
    missing.pkgPath = m_dir.filePath(QStringLiteral("does-not-exist.pkg"));
    error.clear();
    QVERIFY(!renderer.open(missing, RenderBackendPreference::Auto, &error));
    QVERIFY(!error.isEmpty());

    // 只有粒子对象：没有可渲染图层，在创建设备之前就失败
    const QByteArray scene = sceneJson(8, 4, {QStringLiteral(R"({"id":1,"particle":"p.json"})")});
    QVERIFY(!openPkg({{"scene.json", scene}}, &renderer));
    QVERIFY(!renderer.isOpen());

    // 图层的纹理缺失：图层全部无法加载
    if (m_hasVulkan)
    {
        const QByteArray noTexture =
            sceneJson(8, 4, {imageObject(1, QStringLiteral("a"), "4 2 0", "8 4")});
        QVERIFY(!openPkg({{"scene.json", noTexture},
                          {"models/a.json", modelJson(QStringLiteral("a"))},
                          {"materials/a.json",
                           materialJson(QStringLiteral("a"), QStringLiteral("translucent"))}},
                         &renderer));
    }
}

void SceneRendererTest::pkg_rendersLayers()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 场景 8×4：底层红色铺满（normal = 不混合），上层绿色覆盖左半边、alpha 0.5
    const QStringList objects{
        imageObject(1, QStringLiteral("red"), "4 2 0", "8 4"),
        imageObject(2, QStringLiteral("green"), "2 2 0", "4 4", QStringLiteral(R"(,"alpha":0.5)"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/red.json", modelJson(QStringLiteral("red"))},
         {"materials/red.json", materialJson(QStringLiteral("red"), QStringLiteral("normal"))},
         {"materials/red.tex", rgbaTex(solidRgba(4, 4, Qt::red), {4, 4}, {4, 4})},
         {"models/green.json", modelJson(QStringLiteral("green"))},
         {"materials/green.json",
          materialJson(QStringLiteral("green"), QStringLiteral("translucent"))},
         {"materials/green.tex", rgbaTex(solidRgba(4, 4, QColor(0, 255, 0)), {4, 4}, {4, 4})}},
        &renderer));
    QVERIFY(renderer.isOpen());
    QCOMPARE(renderer.backend(), std::optional<RenderBackendKind>(RenderBackendKind::Vulkan));
    QCOMPARE(renderer.sceneSize(), QSize(8, 4));
    QVERIFY(!renderer.isAnimated());

    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QCOMPARE(frame->size(), QSize(16, 8));
    QCOMPARE(frame->format(), QImage::Format_ARGB32_Premultiplied);
    const QColor mixed(128, 128, 0);
    QVERIFY2(isNearColor(frame->pixel(3, 4), mixed), qPrintable(describe(frame->pixel(3, 4))));
    QVERIFY2(isNearColor(frame->pixel(12, 4), Qt::red), qPrintable(describe(frame->pixel(12, 4))));
    QVERIFY2(isNearColor(frame->pixel(0, 0), mixed), qPrintable(describe(frame->pixel(0, 0))));
    QVERIFY2(isNearColor(frame->pixel(15, 7), Qt::red), qPrintable(describe(frame->pixel(15, 7))));
}

void SceneRendererTest::pkg_coversAndCrops()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 场景 8×4：左 1/4 蓝、其余白；输出 8×8 时按高度铺满，可见场景 x = 2..6，蓝色被裁掉
    const QStringList objects{imageObject(1, QStringLiteral("white"), "4 2 0", "8 4"),
                              imageObject(2, QStringLiteral("blue"), "1 2 0", "2 4"),
                              imageObject(3, QStringLiteral("black"), "5 1 0", "2 2")};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/white.json", modelJson(QStringLiteral("white"))},
         {"materials/white.json", materialJson(QStringLiteral("white"), QStringLiteral("normal"))},
         {"materials/white.tex", rgbaTex(solidRgba(2, 2, Qt::white), {2, 2}, {2, 2})},
         {"models/blue.json", modelJson(QStringLiteral("blue"))},
         {"materials/blue.json", materialJson(QStringLiteral("blue"), QStringLiteral("normal"))},
         {"materials/blue.tex", rgbaTex(solidRgba(2, 2, Qt::blue), {2, 2}, {2, 2})},
         {"models/black.json", modelJson(QStringLiteral("black"))},
         {"materials/black.json", materialJson(QStringLiteral("black"), QStringLiteral("normal"))},
         {"materials/black.tex", rgbaTex(solidRgba(2, 2, Qt::black), {2, 2}, {2, 2})}},
        &renderer));

    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    // 输出每列对应 0.5 场景像素：x = 0..1 是场景 2..3（白），没有蓝色
    QVERIFY2(isNearColor(frame->pixel(0, 4), Qt::white), qPrintable(describe(frame->pixel(0, 4))));
    // 黑块在场景 x 4..6、y 0..2（下半）：输出 x 4..7、y 4..7
    QVERIFY2(isNearColor(frame->pixel(6, 6), Qt::black), qPrintable(describe(frame->pixel(6, 6))));
    QVERIFY2(isNearColor(frame->pixel(6, 1), Qt::white), qPrintable(describe(frame->pixel(6, 1))));
    QVERIFY2(isNearColor(frame->pixel(2, 6), Qt::white), qPrintable(describe(frame->pixel(2, 6))));
}

void SceneRendererTest::pkg_cropsPaddedTexture()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 纹理 4×2，有效图像只有左边 2×2（绿），右边补齐区域是红色，不应出现在输出里
    QByteArray pixels;
    for (qint32 row = 0; row < 2; ++row)
    {
        pixels += solidRgba(2, 1, QColor(0, 255, 0));
        pixels += solidRgba(2, 1, Qt::red);
    }
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(4, 4, {imageObject(1, QStringLiteral("pad"), "2 2 0", "4 4")})},
         {"models/pad.json", modelJson(QStringLiteral("pad"))},
         {"materials/pad.json", materialJson(QStringLiteral("pad"), QStringLiteral("normal"))},
         {"materials/pad.tex", rgbaTex(pixels, {4, 2}, {2, 2})}},
        &renderer));
    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    // 最右一列的采样点 u = 0.47，钳制在有效区内；线性过滤会混入少量补齐像素，只检查红色不占主导
    QVERIFY2(isNearColor(frame->pixel(1, 4), QColor(0, 255, 0)),
             qPrintable(describe(frame->pixel(1, 4))));
    QVERIFY2(qRed(frame->pixel(7, 4)) < qGreen(frame->pixel(7, 4)),
             qPrintable(describe(frame->pixel(7, 4))));
}

void SceneRendererTest::looseDirectory_rendersFormats()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    const QString root = m_dir.filePath(QStringLiteral("loose"));
    // BC1 纯蓝块：两个端点都是 565 蓝（0x001F），索引全 0
    ByteWriter block;
    block.u32(0x001F001FU).u32(0U);
    TexSpec bc1;
    bc1.format = kTexDxt1;
    bc1.textureWidth = 4;
    bc1.textureHeight = 4;
    bc1.imageWidth = 4;
    bc1.imageHeight = 4;
    MipSpec bc1Mip;
    bc1Mip.width = 4;
    bc1Mip.height = 4;
    bc1Mip.pixels = block.bytes();

    TexSpec r8;
    r8.format = kTexR8;
    r8.textureWidth = 2;
    r8.textureHeight = 2;
    r8.imageWidth = 2;
    r8.imageHeight = 2;
    MipSpec r8Mip;
    r8Mip.width = 2;
    r8Mip.height = 2;
    r8Mip.pixels = QByteArray(4, static_cast<char>(128));

    const QStringList objects{
        imageObject(1, QStringLiteral("bc"), "2 2 0", "4 4"),
        QStringLiteral(
            R"({"id":5,"name":"leaves","particle":"particles/p.json","origin":"1 1 0"})"),
        imageObject(2, QStringLiteral("gray"), "6 2 0", "4 4")};
    QVERIFY(writeFile(root, QStringLiteral("project.json"),
                      R"({"type":"scene","file":"main.json","title":"t"})"));
    QVERIFY(writeFile(root, QStringLiteral("main.json"), sceneJson(8, 4, objects)));
    QVERIFY(writeFile(root, QStringLiteral("models/bc.json"), modelJson(QStringLiteral("bc"))));
    QVERIFY(writeFile(root, QStringLiteral("materials/bc.json"),
                      materialJson(QStringLiteral("bc"), QStringLiteral("normal"))));
    QVERIFY(writeFile(root, QStringLiteral("materials/bc.tex"), makeTex(bc1, {bc1Mip})));
    QVERIFY(writeFile(root, QStringLiteral("models/gray.json"), modelJson(QStringLiteral("gray"))));
    QVERIFY(writeFile(root, QStringLiteral("materials/gray.json"),
                      materialJson(QStringLiteral("gray"), QStringLiteral("normal"))));
    QVERIFY(writeFile(root, QStringLiteral("materials/gray.tex"), makeTex(r8, {r8Mip})));

    SceneRenderer renderer;
    SceneSource source;
    source.projectDir = root;
    QString error;
    QVERIFY2(renderer.open(source, RenderBackendPreference::Vulkan, &error), qPrintable(error));
    const std::optional<QImage> frame = renderer.render(QSize(8, 4), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(frame->pixel(1, 2), Qt::blue), qPrintable(describe(frame->pixel(1, 2))));
    QVERIFY2(isNearColor(frame->pixel(6, 2), QColor(128, 128, 128)),
             qPrintable(describe(frame->pixel(6, 2))));

    // 重新打开另一个场景前会先关闭当前场景
    QVERIFY(!renderer.open(SceneSource{}, RenderBackendPreference::Auto, nullptr));
    QVERIFY(!renderer.isOpen());
}

void SceneRendererTest::gif_switchesFrames()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 一张 2×1 图像：左像素红、右像素蓝；两帧分别取左、右各 1 像素，每帧 0.1 秒
    TexSpec spec;
    spec.format = kTexRgba;
    spec.flags = kTexGifFlag;
    spec.textureWidth = 2;
    spec.textureHeight = 1;
    spec.imageWidth = 2;
    spec.imageHeight = 1;
    MipSpec mip;
    mip.width = 2;
    mip.height = 1;
    mip.pixels = solidRgba(1, 1, Qt::red) + solidRgba(1, 1, Qt::blue);
    ByteWriter frames;
    frames.cString("TEXS0003").i32(2).i32(1).i32(1);
    for (qint32 frame = 0; frame < 2; ++frame)
    {
        frames.i32(0).f32(0.1F);
        frames.f32(static_cast<float>(frame)).f32(0.0F);  // 子矩形左上角
        frames.f32(1.0F).f32(0.0F).f32(0.0F).f32(1.0F);   // 宽、宽向量 y、高向量 x、高
    }
    const QByteArray tex = makeTex(spec, {mip}) + frames.bytes();

    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(4, 4, {imageObject(1, QStringLiteral("gif"), "2 2 0", "4 4")})},
         {"models/gif.json", modelJson(QStringLiteral("gif"))},
         {"materials/gif.json", materialJson(QStringLiteral("gif"), QStringLiteral("normal"))},
         {"materials/gif.tex", tex}},
        &renderer));
    QVERIFY(renderer.isAnimated());

    QString error;
    const std::optional<QImage> first = renderer.render(QSize(4, 4), 0, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(first->pixel(1, 1), Qt::red), qPrintable(describe(first->pixel(1, 1))));
    const std::optional<QImage> second = renderer.render(QSize(4, 4), 150, &error);
    QVERIFY2(second.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(second->pixel(2, 2), Qt::blue), qPrintable(describe(second->pixel(2, 2))));
    // 200 毫秒后循环回第一帧
    const std::optional<QImage> looped = renderer.render(QSize(4, 4), 250, &error);
    QVERIFY2(looped.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(looped->pixel(1, 1), Qt::red), qPrintable(describe(looped->pixel(1, 1))));
}

void SceneRendererTest::effect_failure_isSkipped()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 图层挂着引用不存在 effect.json 的 effect：只跳过该 effect，图层照常按基础纹理绘制
    const QStringList objects{imageObject(
        1, QStringLiteral("fx"), "2 2 0", "4 4",
        QStringLiteral(R"(,"effects":[{"id":3,"file":"effects/missing/effect.json"}])"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(4, 4, objects)},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(solidRgba(1, 1, Qt::white), {1, 1}, {1, 1})}},
        &renderer));
    QVERIFY(renderer.isOpen());
    // effect 没有执行，场景不算动态
    QVERIFY(!renderer.isAnimated());

    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(frame->pixel(3, 3), Qt::white), qPrintable(describe(frame->pixel(3, 3))));
    QVERIFY2(isNearColor(frame->pixel(0, 0), Qt::white), qPrintable(describe(frame->pixel(0, 0))));
}

void SceneRendererTest::effect_chainCoversFullFrame()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 图层原图上半红、下半蓝，effect 直通：链输出的每一处都必须是图层内容
    QByteArray pixels;
    for (qint32 row = 0; row < 4; ++row)
    {
        pixels += solidRgba(8, 1, Qt::red);
    }
    for (qint32 row = 0; row < 4; ++row)
    {
        pixels += solidRgba(8, 1, Qt::blue);
    }
    const QStringList objects{imageObject(
        1, QStringLiteral("fx"), "4 4 0", "8 8",
        effectAttachment({effectEntry(3, QStringLiteral("effects/pass/effect.json"))}))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 8, objects)},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(pixels, {8, 8}, {8, 8})},
         {"effects/pass/effect.json",
          effectDocument(effectPass(QStringLiteral("materials/pass.json"),
                                    QByteArrayLiteral(R"({"name":"previous","index":0})")))},
         {"effects/pass/materials/pass.json", effectMaterial(QStringLiteral("pass"))},
         {"effects/pass/shaders/pass.vert", effectVertexShader()},
         {"effects/pass/shaders/pass.frag",
          QByteArrayLiteral("uniform sampler2D g_Texture0; // {\"material\": \"previous\"}\n"
                            "varying vec2 v_TexCoord;\n"
                            "void main()\n"
                            "{\n"
                            "    gl_FragColor = texSample2D(g_Texture0, v_TexCoord);\n"
                            "}\n")}},
        &renderer));
    QVERIFY(renderer.isOpen());
    // effect 不引用 g_Time，场景不算动态
    QVERIFY(!renderer.isAnimated());

    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(16, 16), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    QVERIFY2(isNearColor(frame->pixel(0, 0), Qt::red), qPrintable(describe(frame->pixel(0, 0))));
    QVERIFY2(isNearColor(frame->pixel(8, 2), Qt::red), qPrintable(describe(frame->pixel(8, 2))));
    QVERIFY2(isNearColor(frame->pixel(8, 13), Qt::blue), qPrintable(describe(frame->pixel(8, 13))));
    QVERIFY2(isNearColor(frame->pixel(15, 15), Qt::blue),
             qPrintable(describe(frame->pixel(15, 15))));
}

void SceneRendererTest::effect_previousIsEffectInput()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // pass 0 把图层原图换成红色写进 _rt_Used；pass 1 输出 previous（本 effect 的输入）
    const QStringList objects{imageObject(
        1, QStringLiteral("fx"), "4 4 0", "8 8",
        effectAttachment({effectEntry(3, QStringLiteral("effects/pass/effect.json"))}))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 8, objects)},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(solidRgba(8, 8, Qt::green), {8, 8}, {8, 8})},
         {"effects/pass/effect.json",
          effectDocument(effectPass(QStringLiteral("materials/red.json"), QByteArray(),
                                    QStringLiteral("_rt_Used")) +
                             QByteArrayLiteral(",") +
                             effectPass(QStringLiteral("materials/pass.json"),
                                        QByteArrayLiteral(R"({"name":"previous","index":0})")),
                         QByteArrayLiteral(R"({"name":"_rt_Used"})"))},
         {"effects/pass/materials/red.json", effectMaterial(QStringLiteral("red"))},
         {"effects/pass/materials/pass.json", effectMaterial(QStringLiteral("pass"))},
         {"effects/pass/shaders/red.vert", effectVertexShader()},
         {"effects/pass/shaders/red.frag",
          QByteArrayLiteral("void main()\n{\n    gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n}\n")},
         {"effects/pass/shaders/pass.vert", effectVertexShader()},
         {"effects/pass/shaders/pass.frag",
          QByteArrayLiteral("uniform sampler2D g_Texture0; // {\"material\": \"previous\"}\n"
                            "varying vec2 v_TexCoord;\n"
                            "void main()\n"
                            "{\n"
                            "    gl_FragColor = texSample2D(g_Texture0, v_TexCoord);\n"
                            "}\n")}},
        &renderer));
    QVERIFY(renderer.isOpen());
    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    // previous 是本 effect 的输入（图层原图），不是 pass 0 刚写出的红色
    QVERIFY2(isNearColor(frame->pixel(4, 4), Qt::green), qPrintable(describe(frame->pixel(4, 4))));
}

void SceneRendererTest::effect_textureResolutionBuiltin()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // g_TextureNResolution 是 (纹理宽, 纹理高, 图像宽, 图像高)：用一张 16×16 补齐、
    // 有效图像 8×8 的贴图，断言 .z/.x 与 .w/.y 都是 0.5（若误写成 1/尺寸，这里会接近 0）
    const QStringList objects{imageObject(
        1, QStringLiteral("fx"), "4 4 0", "8 8",
        effectAttachment({effectEntry(3, QStringLiteral("effects/pass/effect.json"))}))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 8, objects)},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(solidRgba(8, 8, Qt::white), {8, 8}, {8, 8})},
         {"materials/mats/padded.tex", rgbaTex(solidRgba(16, 16, Qt::white), {16, 16}, {8, 8})},
         {"effects/pass/effect.json",
          effectDocument(effectPass(QStringLiteral("materials/pass.json"),
                                    QByteArrayLiteral(R"({"name":"mats/padded","index":0})")))},
         {"effects/pass/materials/pass.json", effectMaterial(QStringLiteral("pass"))},
         {"effects/pass/shaders/pass.vert", effectVertexShader()},
         {"effects/pass/shaders/pass.frag",
          QByteArrayLiteral(
              "uniform sampler2D g_Texture0;\n"
              "uniform vec4 g_Texture0Resolution;\n"
              "varying vec2 v_TexCoord;\n"
              "void main()\n"
              "{\n"
              "    gl_FragColor = vec4(g_Texture0Resolution.z / g_Texture0Resolution.x,\n"
              "                        g_Texture0Resolution.w / g_Texture0Resolution.y,\n"
              "                        0.0, 1.0);\n"
              "}\n")}},
        &renderer));
    QVERIFY(renderer.isOpen());
    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    const QRgb pixel = frame->pixel(4, 4);
    QVERIFY2(qAbs(qRed(pixel) - 128) <= 2 && qAbs(qGreen(pixel) - 128) <= 2,
             qPrintable(describe(pixel)));
}

void SceneRendererTest::effect_fboTargetsAreUniquePerName()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 两个 effect 各声明一个 FBO：第二个 effect 写自己的目标，不能与第一个共用
    const QString objects = QStringLiteral(
        R"({"id":1,"name":"fx","image":"models/fx.json","origin":"4 4 0","size":"8 8","effects":[)"
        R"({"id":1,"file":"effects/a/effect.json"},{"id":2,"file":"effects/b/effect.json"}]})");
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 8, {objects})},
         {"models/fx.json", modelJson(QStringLiteral("fx"))},
         {"materials/fx.json", materialJson(QStringLiteral("fx"), QStringLiteral("normal"))},
         {"materials/fx.tex", rgbaTex(solidRgba(8, 8, Qt::white), {8, 8}, {8, 8})},
         // effect A：写红色到 _rt_A
         {"effects/a/effect.json", effectDocument(effectPass(QStringLiteral("materials/a.json"),
                                                             QByteArray(), QStringLiteral("_rt_A")),
                                                  QByteArrayLiteral(R"({"name":"_rt_A"})"))},
         {"effects/a/materials/a.json", effectMaterial(QStringLiteral("a"))},
         {"effects/a/shaders/a.vert", effectVertexShader()},
         {"effects/a/shaders/a.frag",
          QByteArrayLiteral("void main()\n{\n    gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n}\n")},
         // effect B：采样 previous 但写蓝色到 _rt_B
         {"effects/b/effect.json",
          effectDocument(effectPass(QStringLiteral("materials/b.json"),
                                    QByteArrayLiteral(R"({"name":"previous","index":0})"),
                                    QStringLiteral("_rt_B")),
                         QByteArrayLiteral(R"({"name":"_rt_B"})"))},
         {"effects/b/materials/b.json", effectMaterial(QStringLiteral("b"))},
         {"effects/b/shaders/b.vert", effectVertexShader()},
         {"effects/b/shaders/b.frag",
          QByteArrayLiteral("uniform sampler2D g_Texture0; // {\"material\": \"previous\"}\n"
                            "varying vec2 v_TexCoord;\n"
                            "void main()\n"
                            "{\n"
                            "    gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0) + "
                            "texSample2D(g_Texture0, v_TexCoord) * 0.0;\n"
                            "}\n")}},
        &renderer));
    QVERIFY(renderer.isOpen());
    QString error;
    const std::optional<QImage> frame = renderer.render(QSize(8, 8), 0, &error);
    QVERIFY2(frame.has_value(), qPrintable(error));
    // 第二个 effect 的结果是蓝：它的目标与第一个 effect 的 _rt_A 不是同一个
    QVERIFY2(isNearColor(frame->pixel(4, 4), Qt::blue), qPrintable(describe(frame->pixel(4, 4))));
}

void SceneRendererTest::render_sizeHandling()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(4, 4, {imageObject(1, QStringLiteral("w"), "2 2 0", "4 4")})},
         {"models/w.json", modelJson(QStringLiteral("w"))},
         {"materials/w.json", materialJson(QStringLiteral("w"), QStringLiteral("normal"))},
         {"materials/w.tex", rgbaTex(solidRgba(1, 1, Qt::white), {1, 1}, {1, 1})}},
        &renderer));
    QString error;
    QVERIFY(!renderer.render(QSize(), 0, &error).has_value());
    QVERIFY(!renderer.render(QSize(0, 10), 0, &error).has_value());
    QVERIFY(!renderer.render(QSize(20000, 10), 0, &error).has_value());
    QVERIFY(!renderer.render(QSize(7681, 4321), 0, &error).has_value());

    for (const QSize size : {QSize(3, 5), QSize(64, 32), QSize(3, 5)})
    {
        const std::optional<QImage> frame = renderer.render(size, 0, &error);
        QVERIFY2(frame.has_value(), qPrintable(error));
        QCOMPARE(frame->size(), size);
        QVERIFY(isNearColor(frame->pixel(size.width() - 1, size.height() - 1), Qt::white));
    }

    // 移动后源对象为空，目标对象可继续渲染
    SceneRenderer moved(std::move(renderer));
    QVERIFY(moved.isOpen());
    QVERIFY(moved.render(QSize(4, 4), 0, &error).has_value());
}

void SceneRendererTest::externalTarget_receivesFrame()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 场景 8×4：底层红色铺满、上层绿色覆盖左半边，输出 16×8（与场景同宽高比，不裁切）
    const QStringList objects{
        imageObject(1, QStringLiteral("red"), "4 2 0", "8 4"),
        imageObject(2, QStringLiteral("green"), "2 2 0", "4 4", QStringLiteral(R"(,"alpha":0.5)"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/red.json", modelJson(QStringLiteral("red"))},
         {"materials/red.json", materialJson(QStringLiteral("red"), QStringLiteral("normal"))},
         {"materials/red.tex", rgbaTex(solidRgba(4, 4, Qt::red), {4, 4}, {4, 4})},
         {"models/green.json", modelJson(QStringLiteral("green"))},
         {"materials/green.json",
          materialJson(QStringLiteral("green"), QStringLiteral("translucent"))},
         {"materials/green.tex", rgbaTex(solidRgba(4, 4, QColor(0, 255, 0)), {4, 4}, {4, 4})}},
        &renderer));

    const QSize target(16, 8);
    QString error;
    SharedBgraTexture shared;
    QVERIFY2(shared.create(target, &error), qPrintable(error));
    if (!renderer.prepareExternalTargets({shared.handle}, target, &error))
    {
        QSKIP(qPrintable(QStringLiteral("共享纹理不能导入 Vulkan：") + error));
    }
    QVERIFY(renderer.hasExternalTargets());
    QVERIFY2(renderer.renderToExternal(0, 0, &error), qPrintable(error));

    // 与内部目标渲染的同一帧逐点比对：直出路径不能翻转 y、不能丢混合结果
    const std::optional<QImage> internal = renderer.render(target, 0, &error);
    QVERIFY2(internal.has_value(), qPrintable(error));
    const std::array<QPoint, 3> points{QPoint(3, 4), QPoint(12, 4), QPoint(0, 0)};
    for (const QPoint& point : points)
    {
        const std::array<quint8, 4> bgra = shared.readPixel(point.x(), point.y(), &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        // 内部帧是 ARGB32 预乘；不透明像素的预乘值等于原值
        const QRgb expected = internal->pixel(point.x(), point.y());
        QVERIFY2(qAbs(static_cast<qint32>(bgra[0]) - qBlue(expected)) <= kTolerance &&
                     qAbs(static_cast<qint32>(bgra[1]) - qGreen(expected)) <= kTolerance &&
                     qAbs(static_cast<qint32>(bgra[2]) - qRed(expected)) <= kTolerance &&
                     qAbs(static_cast<qint32>(bgra[3]) - qAlpha(expected)) <= kTolerance,
                 qPrintable(QStringLiteral("(%1,%2) 直出 %3,%4,%5,%6 与内部 %7,%8,%9,%10 不符")
                                .arg(point.x())
                                .arg(point.y())
                                .arg(bgra[0])
                                .arg(bgra[1])
                                .arg(bgra[2])
                                .arg(bgra[3])
                                .arg(qRed(expected))
                                .arg(qGreen(expected))
                                .arg(qBlue(expected))
                                .arg(qAlpha(expected))));
    }
    renderer.close();
}

void SceneRendererTest::externalTarget_animatesPuppet()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 矩形网格 + 单骨动画：t=0 时贴图铺满图层，t=1000ms 时整体右移 1 个场景单位（2 像素）
    MdlSpec spec;
    spec.quadMesh = true;
    spec.meshWidth = 8.0F;
    spec.meshHeight = 4.0F;
    spec.boneX = 0.0F;
    spec.boneY = 0.0F;
    spec.keyXStep = 1.0F;
    spec.keyY = 0.0F;
    spec.keyAngleStep = 0.0F;
    spec.keyScaleY = 1.0F;
    spec.fps = 1.0F;
    const QByteArray texture = rgbaTex(solidRgba(2, 2, Qt::red), {2, 2}, {2, 2});
    const QStringList objects{
        imageObject(1, QStringLiteral("pup"), "4 2 0", "8 4",
                    QStringLiteral(R"(,"animationlayers":[{"animation":7}])"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/pup.json",
          modelJsonWithPuppet(QStringLiteral("pup"), QStringLiteral("models/pup_puppet.mdl"))},
         {"models/pup_puppet.mdl", makeMdlBytes(spec)},
         {"materials/pup.json", materialJson(QStringLiteral("pup"), QStringLiteral("normal"))},
         {"materials/pup.tex", texture}},
        &renderer));

    const QSize target(16, 8);
    QString error;
    SharedBgraTexture shared;
    QVERIFY2(shared.create(target, &error), qPrintable(error));
    if (!renderer.prepareExternalTargets({shared.handle}, target, &error))
    {
        QSKIP(qPrintable(QStringLiteral("共享纹理不能导入 Vulkan：") + error));
    }
    QVERIFY2(renderer.renderToExternal(0, 0, &error), qPrintable(error));
    const std::array<quint8, 4> first = shared.readPixel(8, 4, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY2(renderer.renderToExternal(0, 1000, &error), qPrintable(error));
    const std::array<quint8, 4> later = shared.readPixel(8, 4, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const std::array<quint8, 4> background = shared.readPixel(0, 4, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    // t=0 中心是图层颜色；t=1000ms 图层右移后中心仍是图层颜色（宽度足够），但左边缘回到清屏色，
    // 且两帧中心像素对应的图层位置不同：直接比较左边缘与中心，确认画面真的随时间变化
    QCOMPARE(first[2], static_cast<quint8>(255));  // BGRA：红通道
    QCOMPARE(later[2], static_cast<quint8>(255));
    // 用左边缘对比更直接：t=0 左边缘被图层盖住，t=1000ms 左边缘露出清屏色
    QVERIFY2(background[2] != static_cast<quint8>(255), "左边缘在动画后应露出清屏色");
}

void SceneRendererTest::puppetMesh_matchesQuadPath()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 同一张 2×2 四色纹理：一次按普通四边形画，一次按 puppet 网格画（网格正好是同一矩形）
    const QByteArray texture = rgbaTex(checkerRgba(), {2, 2}, {2, 2});
    const QStringList objects{imageObject(1, QStringLiteral("pup"), "4 2 0", "8 4")};
    QString error;

    SceneRenderer quadRenderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/pup.json", modelJson(QStringLiteral("pup"))},
         {"materials/pup.json", materialJson(QStringLiteral("pup"), QStringLiteral("normal"))},
         {"materials/pup.tex", texture}},
        &quadRenderer));
    const std::optional<QImage> quad = quadRenderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(quad.has_value(), qPrintable(error));

    MdlSpec spec;
    spec.quadMesh = true;
    spec.meshWidth = 8.0F;
    spec.meshHeight = 4.0F;
    SceneRenderer meshRenderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/pup.json",
          modelJsonWithPuppet(QStringLiteral("pup"), QStringLiteral("models/pup_puppet.mdl"))},
         {"models/pup_puppet.mdl", makeMdlBytes(spec)},
         {"materials/pup.json", materialJson(QStringLiteral("pup"), QStringLiteral("normal"))},
         {"materials/pup.tex", texture}},
        &meshRenderer));
    const std::optional<QImage> mesh = meshRenderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(mesh.has_value(), qPrintable(error));
    // 网格路径必须与四边形路径完全一致：位置映射、uv 方向、混合结果都不能有偏差
    QCOMPARE(mesh->convertToFormat(QImage::Format_ARGB32),
             quad->convertToFormat(QImage::Format_ARGB32));
    QVERIFY(!isUniform(*mesh));
}

void SceneRendererTest::puppetMesh_animatesWithBones()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 网格覆盖 8×4 的图层，骨骼 rest 在原点；动画每帧把图层整体右移 1 个单位（2 像素），
    // fps = 1、两帧：t=0 时位移 0（与静态一致），t=1000ms 时位移 1 个单位。
    MdlSpec spec;
    spec.quadMesh = true;
    spec.meshWidth = 8.0F;
    spec.meshHeight = 4.0F;
    spec.boneX = 0.0F;
    spec.boneY = 0.0F;
    spec.keyXStep = 1.0F;
    spec.keyY = 0.0F;
    spec.keyAngleStep = 0.0F;
    spec.keyScaleY = 1.0F;
    spec.fps = 1.0F;
    const QByteArray texture = rgbaTex(solidRgba(2, 2, Qt::red), {2, 2}, {2, 2});
    // 对象引用一条动画层（id 7 与合成模型里的动画 id 一致）
    const QStringList objects{
        imageObject(1, QStringLiteral("pup"), "4 2 0", "8 4",
                    QStringLiteral(R"(,"animationlayers":[{"animation":7}])"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/pup.json",
          modelJsonWithPuppet(QStringLiteral("pup"), QStringLiteral("models/pup_puppet.mdl"))},
         {"models/pup_puppet.mdl", makeMdlBytes(spec)},
         {"materials/pup.json", materialJson(QStringLiteral("pup"), QStringLiteral("normal"))},
         {"materials/pup.tex", texture}},
        &renderer));

    QString error;
    const std::optional<QImage> first = renderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    const std::optional<QImage> later = renderer.render(QSize(16, 8), 1000, &error);
    QVERIFY2(later.has_value(), qPrintable(error));

    // t=0 时整幅都被图层盖住；t=1000ms 时整体右移 2 像素，左边两列露出清屏色
    QCOMPARE(first->pixel(0, 4), QColor(Qt::red).rgb());
    QCOMPARE(first->pixel(15, 4), QColor(Qt::red).rgb());
    QVERIFY(later->pixel(0, 4) != QColor(Qt::red).rgb());
    QCOMPARE(later->pixel(0, 4), later->pixel(0, 0));
    for (qint32 x = 0; x < 14; ++x)
    {
        QCOMPARE(later->pixel(x + 2, 6), first->pixel(x, 6));
    }
}

void SceneRendererTest::particleLayer_rendersAndMoves()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 一个粒子图层：中心生成、向下落、寿命 4 秒、上限 4 个
    const QByteArray preset = QByteArrayLiteral(
        R"({"material":"materials/p.particle.json","maxcount":4,"starttime":1,
            "emitter":[{"name":"sphererandom","origin":"4 3 0","rate":2}],
            "initializer":[{"name":"lifetimerandom","min":4,"max":4},
                           {"name":"sizerandom","min":3,"max":3},
                           {"name":"velocityrandom","min":"0 -2 0","max":"0 -2 0"}],
            "operator":[{"name":"movement","gravity":"0 0 0"}],
            "renderer":[{"name":"sprite"}]})");
    const QStringList objects{
        QStringLiteral(R"({"id":9,"name":"petals","particle":"particles/p.leaf.json"})")};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"particles/p.leaf.json", preset},
         {"materials/p.particle.json",
          materialJson(QStringLiteral("p"), QStringLiteral("translucent"))},
         {"materials/p.tex", rgbaTex(solidRgba(2, 2, Qt::white), {2, 2}, {2, 2})},
         {"materials/p.tex-json", QByteArrayLiteral(R"({"spritesheetsequences":[{"frames":1}]})")}},
        &renderer));

    QString error;
    const std::optional<QImage> first = renderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    const std::optional<QImage> later = renderer.render(QSize(16, 8), 1500, &error);
    QVERIFY2(later.has_value(), qPrintable(error));
    const std::optional<QImage> repeat = renderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(repeat.has_value(), qPrintable(error));
    // 12 s 与 13 s：粒子目标步数不设上限，两帧必须仍有差异（本场景没有 effect，
    // 差异只可能来自粒子推进），否则说明播放 10 秒后粒子停住了
    const std::optional<QImage> late = renderer.render(QSize(16, 8), 12000, &error);
    QVERIFY2(late.has_value(), qPrintable(error));
    const std::optional<QImage> later2 = renderer.render(QSize(16, 8), 13000, &error);
    QVERIFY2(later2.has_value(), qPrintable(error));
    QVERIFY2(late->convertToFormat(QImage::Format_ARGB32) !=
                 later2->convertToFormat(QImage::Format_ARGB32),
             "12 s 与 13 s 的画面完全相同，粒子在 10 秒后停止了推进");

    // 画面里确实画出了粒子（不是纯清屏色）
    qint32 litPixels = 0;
    for (qint32 y = 0; y < first->height(); ++y)
    {
        for (qint32 x = 0; x < first->width(); ++x)
        {
            litPixels += first->pixel(x, y) == QColor(Qt::black).rgb() ? 0 : 1;
        }
    }
    QVERIFY2(litPixels > 0, "粒子图层没有画出任何像素");
    // 时间推进后画面变化；同一时刻重复渲染逐像素一致
    QVERIFY(first->convertToFormat(QImage::Format_ARGB32) !=
            later->convertToFormat(QImage::Format_ARGB32));
    QCOMPARE(repeat->convertToFormat(QImage::Format_ARGB32),
             first->convertToFormat(QImage::Format_ARGB32));
}

void SceneRendererTest::puppetMesh_weightsTwoBones()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 两块骨骼：bone0 不动、bone1 每帧右移 1 个单位；顶点两骨各占 50% → 位移是两者平均（0.5 单位 =
    // 1 像素）
    MdlSpec spec;
    spec.quadMesh = true;
    spec.meshWidth = 8.0F;
    spec.meshHeight = 4.0F;
    spec.boneX = 0.0F;
    spec.boneY = 0.0F;
    spec.boneCount = 2;
    spec.keyY = 0.0F;
    spec.keyAngleStep = 0.0F;
    spec.keyScaleY = 1.0F;
    spec.fps = 1.0F;
    spec.keyXStepByBone = {0.0F, 1.0F, 0.0F, 0.0F};
    spec.vertexBones = {0U, 1U, 0U, 0U};
    spec.vertexWeights = {0.5F, 0.5F, 0.0F, 0.0F};
    const QByteArray texture = rgbaTex(solidRgba(2, 2, Qt::red), {2, 2}, {2, 2});
    const QStringList objects{
        imageObject(1, QStringLiteral("pup"), "4 2 0", "8 4",
                    QStringLiteral(R"(,"animationlayers":[{"animation":7}])"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/pup.json",
          modelJsonWithPuppet(QStringLiteral("pup"), QStringLiteral("models/pup_puppet.mdl"))},
         {"models/pup_puppet.mdl", makeMdlBytes(spec)},
         {"materials/pup.json", materialJson(QStringLiteral("pup"), QStringLiteral("normal"))},
         {"materials/pup.tex", texture}},
        &renderer));

    QString error;
    const std::optional<QImage> first = renderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    const std::optional<QImage> later = renderer.render(QSize(16, 8), 1000, &error);
    QVERIFY2(later.has_value(), qPrintable(error));
    // 每帧位移 0.5 个场景单位 = 输出上的 1 像素：逐像素比对左移 1 像素
    QCOMPARE(first->pixel(0, 4), QColor(Qt::red).rgb());
    for (qint32 x = 0; x < 15; ++x)
    {
        QCOMPARE(later->pixel(x + 1, 6), first->pixel(x, 6));
    }
    QVERIFY(later->pixel(0, 4) != QColor(Qt::red).rgb());
}

void SceneRendererTest::puppetMesh_tooManyBonesFallsBackToStatic()
{
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 65 根骨骼超过 kMaxMeshBones（64）：不建网格，按静态贴图绘制，画面不随时间变化
    MdlSpec spec;
    spec.quadMesh = true;
    spec.meshWidth = 8.0F;
    spec.meshHeight = 4.0F;
    spec.boneCount = 65;
    spec.vertexBones = {0U, 0U, 0U, 0U};
    spec.vertexWeights = {1.0F, 0.0F, 0.0F, 0.0F};
    const QByteArray texture = rgbaTex(checkerRgba(), {2, 2}, {2, 2});
    const QStringList objects{
        imageObject(1, QStringLiteral("pup"), "4 2 0", "8 4",
                    QStringLiteral(R"(,"animationlayers":[{"animation":7}])"))};
    SceneRenderer renderer;
    QVERIFY(openPkg(
        {{"scene.json", sceneJson(8, 4, objects)},
         {"models/pup.json",
          modelJsonWithPuppet(QStringLiteral("pup"), QStringLiteral("models/pup_puppet.mdl"))},
         {"models/pup_puppet.mdl", makeMdlBytes(spec)},
         {"materials/pup.json", materialJson(QStringLiteral("pup"), QStringLiteral("normal"))},
         {"materials/pup.tex", texture}},
        &renderer));
    QString error;
    const std::optional<QImage> first = renderer.render(QSize(16, 8), 0, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    const std::optional<QImage> later = renderer.render(QSize(16, 8), 1000, &error);
    QVERIFY2(later.has_value(), qPrintable(error));
    QCOMPARE(later->convertToFormat(QImage::Format_ARGB32),
             first->convertToFormat(QImage::Format_ARGB32));
}

void SceneRendererTest::realSample_renders()
{
    const QString pkgPath = qEnvironmentVariable("MYDOCK_WE_SAMPLE_PKG");
    if (pkgPath.isEmpty())
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    SceneSource source;
    source.pkgPath = pkgPath;
    source.projectDir = QFileInfo(pkgPath).absolutePath();
    source.weAssetsDir = qEnvironmentVariable("MYDOCK_WE_ASSETS");

    SceneRenderer renderer;
    // 生产路径（FrameProducer）会给纹理设解码上限；样本用例同样设限，覆盖
    // 「大图按上限缩小后解码」这条路径
    renderer.setTextureSizeLimit(QSize(2560, 1440));
    QString error;
    QElapsedTimer timer;
    timer.start();
    QVERIFY2(renderer.open(source, RenderBackendPreference::Auto, &error), qPrintable(error));
    const qint64 openMs = timer.elapsed();

    const QSize target(2560, 1440);
    timer.restart();
    const std::optional<QImage> frame = renderer.render(target, 0, &error);
    const qint64 firstMs = timer.elapsed();
    QVERIFY2(frame.has_value(), qPrintable(error));
    timer.restart();
    const std::optional<QImage> again = renderer.render(target, 33, &error);
    const qint64 secondMs = timer.elapsed();
    QVERIFY2(again.has_value(), qPrintable(error));

    QCOMPARE(frame->size(), target);
    QVERIFY(!frame->isNull());
    QVERIFY2(!isUniform(*frame), "渲染结果是纯色");

    const QString output =
        QDir(QDir::tempPath()).filePath(QStringLiteral("mydock_scene_sample.png"));
    QVERIFY2(frame->save(output, "PNG"), qPrintable(output));
    qInfo().noquote() << "场景构图" << renderer.sceneSize() << "动画" << renderer.isAnimated();
    qInfo().noquote() << "打开耗时" << openMs << "ms，首帧" << firstMs << "ms，第二帧" << secondMs
                      << "ms";
    qInfo().noquote() << "输出 PNG：" << QDir::toNativeSeparators(output);
}

void SceneRendererTest::realSample_animatesWithEffects()
{
    const QString pkgPath = qEnvironmentVariable("MYDOCK_WE_SAMPLE_PKG");
    if (pkgPath.isEmpty())
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    SceneSource source;
    source.pkgPath = pkgPath;
    source.projectDir = QFileInfo(pkgPath).absolutePath();
    source.weAssetsDir = qEnvironmentVariable("MYDOCK_WE_ASSETS");

    SceneRenderer renderer;
    QString error;
    QVERIFY2(renderer.open(source, RenderBackendPreference::Auto, &error), qPrintable(error));
    // 样本里挂着随 g_Time 变化的 effect，场景必须被判为动态
    QVERIFY2(renderer.isAnimated(), "挂着时间相关 effect 的场景没有被判为动态");

    const QSize target(1280, 720);
    const std::optional<QImage> first = renderer.render(target, 0, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    const std::optional<QImage> later = renderer.render(target, 2000, &error);
    QVERIFY2(later.has_value(), qPrintable(error));
    QCOMPARE(later->size(), target);

    // 逐像素比较：effect 生效时两帧必须有明显差异
    const QImage a = first->convertToFormat(QImage::Format_ARGB32);
    const QImage b = later->convertToFormat(QImage::Format_ARGB32);
    qint64 differing = 0;
    for (qint32 y = 0; y < a.height(); ++y)
    {
        const QRgb* rowA = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const QRgb* rowB = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (qint32 x = 0; x < a.width(); ++x)
        {
            if (rowA[x] != rowB[x])
            {
                ++differing;
            }
        }
    }
    const qreal ratio =
        static_cast<qreal>(differing) / (static_cast<qreal>(a.width()) * a.height());
    qInfo().noquote() << "t=0 与 t=2000ms 的差异像素比例" << ratio;
    QVERIFY2(ratio > 0.001,
             qPrintable(QStringLiteral("两帧几乎相同，effect 可能没有生效：%1").arg(ratio)));

    // 同一时刻重复渲染必须逐像素一致：确认差异来自时间，不是渲染噪声
    const std::optional<QImage> repeat = renderer.render(target, 0, &error);
    QVERIFY2(repeat.has_value(), qPrintable(error));
    QCOMPARE(repeat->convertToFormat(QImage::Format_ARGB32), a);

    const QString output =
        QDir(QDir::tempPath()).filePath(QStringLiteral("mydock_scene_t2000.png"));
    QVERIFY2(later->save(output, "PNG"), qPrintable(output));
    const QString firstOutput =
        QDir(QDir::tempPath()).filePath(QStringLiteral("mydock_scene_t0.png"));
    QVERIFY2(first->save(firstOutput, "PNG"), qPrintable(firstOutput));
    qInfo().noquote() << "输出 PNG：" << QDir::toNativeSeparators(output);
}
void SceneRendererTest::realSample_particleCriterion()
{
    const QString pkgPath = qEnvironmentVariable("MYDOCK_WE_SAMPLE_PKG");
    if (pkgPath.isEmpty())
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    // 1) 用公开接口解析同一份 pkg，算出粒子在图上的包围盒（与渲染器同样的种子与重放步长）
    const std::unique_ptr<PkgArchive> archive = PkgArchive::open(pkgPath, nullptr);
    QVERIFY(archive != nullptr);
    QString error;
    const std::optional<QByteArray> sceneBytes =
        archive->read(QStringLiteral("scene.json"), &error);
    QVERIFY2(sceneBytes.has_value(), qPrintable(error));
    const std::optional<SceneDocument> document = parseSceneDocument(*sceneBytes, &error);
    QVERIFY2(document.has_value(), qPrintable(error));
    const AssetReader reader = [&archive](const QString& path) -> std::optional<QByteArray>
    {
        return archive->read(path, nullptr);
    };
    const SceneGraph graph = buildSceneGraph(*document, reader);

    const QSize target(640, 360);
    QRectF box;
    for (const SceneLayer& layer : graph.layers)
    {
        if (layer.particle == nullptr)
        {
            continue;
        }
        ParticleSystem system(*layer.particle, layer.particleInstance,
                              static_cast<quint32>(layer.objectId));
        constexpr qreal kStepSeconds = 1.0 / 60.0;
        const qreal goal = qMin(3.0, 10.0);
        for (qreal elapsed = 0.0; elapsed + kStepSeconds <= goal; elapsed += kStepSeconds)
        {
            system.advance(kStepSeconds);
        }
        for (const ParticleState& particle : system.particles())
        {
            const qreal radius = qMax(0.0, particle.size) * 0.5;
            // 粒子位置在图层局部坐标里：先套图层变换，才是场景坐标
            const QPointF center =
                layer.transform.map(QPointF(particle.position.x(), particle.position.y()));
            const QRectF quad(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0);
            box = box.isNull() ? quad : box.united(quad);
        }
    }
    qInfo().noquote() << "粒子图层数" << graph.layers.size() << "包围盒(场景)" << box << "场景尺寸"
                      << graph.sceneSize;
    QVERIFY2(!box.isNull(), "场景里没有粒子图层");

    // 2) 场景坐标（y 向上）→ 输出像素（y 向下，等比铺满 + 居中裁切）
    const QSizeF sceneSize(graph.sceneSize);
    const qreal scale = qMax(static_cast<qreal>(target.width()) / sceneSize.width(),
                             static_cast<qreal>(target.height()) / sceneSize.height());
    const qreal offsetX = (target.width() - sceneSize.width() * scale) / 2.0;
    const qreal offsetY = (target.height() - sceneSize.height() * scale) / 2.0;
    const QRectF pixelBox(offsetX + box.left() * scale,
                          offsetY + (sceneSize.height() - box.bottom()) * scale,
                          box.width() * scale, box.height() * scale);
    const QRect clipped = pixelBox.toAlignedRect().intersected(QRect(QPoint(0, 0), target));
    QVERIFY2(clipped.width() > 4 && clipped.height() > 4, "粒子包围盒过小，无法度量");

    // 3) 渲染 t=0.5s 与 t=3s，比较包围盒内与整幅的差异
    SceneSource source;
    source.pkgPath = pkgPath;
    source.projectDir = QFileInfo(pkgPath).absolutePath();
    source.weAssetsDir = qEnvironmentVariable("MYDOCK_WE_ASSETS");
    SceneRenderer renderer;
    QVERIFY2(renderer.open(source, RenderBackendPreference::Auto, &error), qPrintable(error));
    const std::optional<QImage> early = renderer.render(target, 500, &error);
    QVERIFY2(early.has_value(), qPrintable(error));
    const std::optional<QImage> late = renderer.render(target, 3000, &error);
    QVERIFY2(late.has_value(), qPrintable(error));

    const auto ratio = [](const QImage& a, const QImage& b, const QRect& area) -> qreal
    {
        qint64 differing = 0;
        for (qint32 y = area.top(); y <= area.bottom(); ++y)
        {
            for (qint32 x = area.left(); x <= area.right(); ++x)
            {
                differing += a.pixel(x, y) == b.pixel(x, y) ? 0 : 1;
            }
        }
        return static_cast<qreal>(differing) / (static_cast<qreal>(area.width()) * area.height());
    };
    const qreal boxRatio = ratio(*early, *late, clipped);
    const qreal fullRatio = ratio(*early, *late, QRect(QPoint(0, 0), target));
    qInfo().noquote() << "粒子包围盒内差异" << boxRatio << "整幅差异" << fullRatio << "包围盒"
                      << clipped;
    // 判据（2026-12-10 维护者确认收窄为 8%）：包围盒内差异 > 8%，整幅 > 2.5%
    QVERIFY2(boxRatio > 0.08, qPrintable(QStringLiteral("粒子包围盒内差异不足：%1").arg(boxRatio)));
    QVERIFY2(fullRatio > 0.025, qPrintable(QStringLiteral("整幅差异不足：%1").arg(fullRatio)));
}

void SceneRendererTest::realSample_animationAcrossTime()
{
    const QString pkgPath = qEnvironmentVariable("MYDOCK_WE_SAMPLE_PKG");
    if (pkgPath.isEmpty())
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    if (!m_hasVulkan)
    {
        QSKIP(qPrintable(QStringLiteral("没有 Vulkan 设备：") + m_vulkanError));
    }
    SceneSource source;
    source.pkgPath = pkgPath;
    source.projectDir = QFileInfo(pkgPath).absolutePath();
    source.weAssetsDir = qEnvironmentVariable("MYDOCK_WE_ASSETS");

    SceneRenderer renderer;
    QString error;
    QVERIFY2(renderer.open(source, RenderBackendPreference::Auto, &error), qPrintable(error));

    const QSize target(640, 360);
    const std::array<qint64, 6> times{0, 1000, 2000, 3000, 4000, 5000};
    QList<QImage> frames;
    for (const qint64 timeMs : times)
    {
        const std::optional<QImage> frame = renderer.render(target, timeMs, &error);
        QVERIFY2(frame.has_value(), qPrintable(error));
        frames.append(frame->convertToFormat(QImage::Format_ARGB32));
    }
    // 与首帧比较：记录每个时刻的差异像素比例，最大者应达到「动画图层真的在动」的量级
    qreal maxRatio = 0.0;
    for (qsizetype index = 1; index < frames.size(); ++index)
    {
        qint64 differing = 0;
        for (qint32 y = 0; y < target.height(); ++y)
        {
            const QRgb* rowA = reinterpret_cast<const QRgb*>(frames.at(0).constScanLine(y));
            const QRgb* rowB = reinterpret_cast<const QRgb*>(frames.at(index).constScanLine(y));
            for (qint32 x = 0; x < target.width(); ++x)
            {
                differing += rowA[x] != rowB[x] ? 1 : 0;
            }
        }
        const qreal ratio =
            static_cast<qreal>(differing) / (static_cast<qreal>(target.width()) * target.height());
        qInfo().noquote()
            << QStringLiteral("t=%1ms 与 t=0 的差异像素比例").arg(times[static_cast<size_t>(index)])
            << ratio;
        maxRatio = qMax(maxRatio, ratio);
    }
    qInfo().noquote() << "最大差异像素比例" << maxRatio;
    // 至少要有可见变化，否则说明动画图层根本没动
    QVERIFY2(maxRatio > 0.001,
             qPrintable(QStringLiteral("扫了 5 个时刻都没有可见变化：%1").arg(maxRatio)));
    // 同一 timeMs 再渲染一次：必须逐像素一致（渲染侧按整数步推进，回退重放走同一串步）
    const std::optional<QImage> repeated = renderer.render(target, times.at(4), &error);
    QVERIFY2(repeated.has_value(), qPrintable(error));
    const QImage repeatedArgb = repeated->convertToFormat(QImage::Format_ARGB32);
    qint64 replayDiffering = 0;
    for (qint32 y = 0; y < target.height(); ++y)
    {
        const QRgb* rowA = reinterpret_cast<const QRgb*>(repeatedArgb.constScanLine(y));
        const QRgb* rowB = reinterpret_cast<const QRgb*>(frames.at(4).constScanLine(y));
        for (qint32 x = 0; x < target.width(); ++x)
        {
            replayDiffering += rowA[x] != rowB[x] ? 1 : 0;
        }
    }
    const qreal replayRatio = static_cast<qreal>(replayDiffering) /
                              (static_cast<qreal>(target.width()) * target.height());
    qInfo().noquote() << "同刻重渲染差异比例" << replayRatio;
    // 同一 timeMs 必须逐像素一致：渲染侧按「场景时间 → 整数步数」推进粒子，回退重建后
    // 走的是同一串步，所以这里要求严格相等
    QCOMPARE(replayRatio, 0.0);
    // 整场景 12 s 与 13 s 仍要有差异：粒子与 effect 都在推进，完全一致说明某一路停住了
    // 粒子永久冻结（人物/effect 还在动，只有花瓣停住）。这里对比 12 s 与 13 s 两帧
    const std::optional<QImage> lateA = renderer.render(target, 12000, &error);
    const std::optional<QImage> lateB = renderer.render(target, 13000, &error);
    QVERIFY2(lateA.has_value(), qPrintable(error));
    QVERIFY2(lateB.has_value(), qPrintable(error));
    const QImage lateAArgb = lateA->convertToFormat(QImage::Format_ARGB32);
    const QImage lateBArgb = lateB->convertToFormat(QImage::Format_ARGB32);
    qint64 lateDiffering = 0;
    for (qint32 y = 0; y < target.height(); ++y)
    {
        const QRgb* rowA = reinterpret_cast<const QRgb*>(lateAArgb.constScanLine(y));
        const QRgb* rowB = reinterpret_cast<const QRgb*>(lateBArgb.constScanLine(y));
        for (qint32 x = 0; x < target.width(); ++x)
        {
            lateDiffering += rowA[x] != rowB[x] ? 1 : 0;
        }
    }
    const qreal lateRatio =
        static_cast<qreal>(lateDiffering) / (static_cast<qreal>(target.width()) * target.height());
    qInfo().noquote() << "t=12000 与 t=13000 的差异像素比例" << lateRatio;
    QVERIFY2(lateRatio > 0.005,
             qPrintable(QStringLiteral("10 秒后粒子不再推进：%1").arg(lateRatio)));
    // 上限只用于「别把整幅换掉当动画」。本样本（神里樱花）同时挂了 shake / waterripple / waterwaves
    // 三条会动整层的效果，5 个时刻里最大差异约 42%，
    // 按 60% 留余量；真正的「渲染不稳定」由上面的同刻逐像素一致断言守住
    QVERIFY2(maxRatio < 0.6,
             qPrintable(QStringLiteral("变化过大，可能是渲染不稳定：%1").arg(maxRatio)));
}

QTEST_GUILESS_MAIN(SceneRendererTest)

#include "tst_scenerenderer.moc"
