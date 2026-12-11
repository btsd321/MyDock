/**
 * @file   tst_scenegraph.cpp
 * @brief  SceneGraph 单测：用合成的 SceneDocument 与模型 / 材质 json 验证图层组装。
 *
 * @details
 * 覆盖图层顺序、parent 变换与可见性级联、混合模式映射、不支持对象的跳过、纹理名解析、
 * 等比铺满投影与 GIF 帧选择。全部是纯 CPU 逻辑，不创建渲染设备。
 */
#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QTest>
#include <optional>

#include <QMatrix4x4>
#include <QVector3D>
#include <QVector4D>

#include "MdlTestBytes.hpp"
#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/format/TexFile.hpp"
#include "wallpaper/scene/SceneGraph.hpp"

using my_dock::wallpaper::format::SceneDocument;
using my_dock::wallpaper::format::SceneObject;
using my_dock::wallpaper::format::SceneObjectKind;
using my_dock::wallpaper::format::TexFrame;
using my_dock::wallpaper::format::testing::makeMdlBytes;
using my_dock::wallpaper::format::testing::MdlSpec;
using my_dock::wallpaper::rhi::BlendMode;
using my_dock::wallpaper::rhi::kMaxTextureEdge;
using my_dock::wallpaper::scene::AssetReader;
using my_dock::wallpaper::scene::SceneGraph;
using my_dock::wallpaper::scene::SceneLayer;

namespace scene = my_dock::wallpaper::scene;

namespace
{
/// 浮点比较容差。
constexpr float kEpsilon = 1e-3F;

/**
 * @brief 判断两个向量是否在容差内相等。
 * @param lhs 实际值。
 * @param rhs 期望值。
 * @return 各分量差的绝对值都不超过 kEpsilon 时返回 true。
 */
bool isNearVector(const QVector3D& lhs, const QVector3D& rhs)
{
    return qAbs(lhs.x() - rhs.x()) <= kEpsilon && qAbs(lhs.y() - rhs.y()) <= kEpsilon &&
           qAbs(lhs.z() - rhs.z()) <= kEpsilon;
}

/**
 * @brief 合成的资源表：路径 → 内容。
 */
class FakeAssets final
{
public:
    /**
     * @brief 加一个图层用的模型 + 材质。
     * @param name 资源名（模型 `models/<name>.json`、材质 `materials/<name>.json`、纹理
     * `<name>`）。
     * @param blending 材质混合模式原文。
     * @param puppet 模型 json 里的 `puppet` 字段；空表示普通图片图层。
     */
    void addLayer(const QString& name, const QString& blending, const QString& puppet = QString())
    {
        QString model = QStringLiteral(R"({"material":"materials/%1.json"})").arg(name);
        if (!puppet.isEmpty())
        {
            model.chop(1);  // 去掉结尾的 '}'
            model += QStringLiteral(R"(,"puppet":"%1"})").arg(puppet);
        }
        m_files.insert(QStringLiteral("models/%1.json").arg(name), model.toUtf8());
        m_files.insert(
            QStringLiteral("materials/%1.json").arg(name),
            QStringLiteral(
                R"({"passes":[{"shader":"genericimage4","blending":"%2","textures":["%1"]}]})")
                .arg(name, blending)
                .toUtf8());
    }

    /**
     * @brief 直接放一个文件。
     * @param path 路径。
     * @param bytes 内容。
     */
    void put(const QString& path, const QByteArray& bytes)
    {
        m_files.insert(path, bytes);
    }

    /// @brief 读资源的回调。
    AssetReader reader() const
    {
        const QHash<QString, QByteArray> files = m_files;
        return [files](const QString& path) -> std::optional<QByteArray>
        {
            const auto found = files.constFind(path);
            if (found == files.constEnd())
            {
                return std::nullopt;
            }
            return *found;
        };
    }

private:
    QHash<QString, QByteArray> m_files;  ///< 路径 → 内容
};

/**
 * @brief 造一个 image 对象。
 * @param id 对象 id。
 * @param name 资源名（模型 `models/<name>.json`）。
 * @return 对象。
 */
SceneObject imageObject(qint32 id, const QString& name)
{
    SceneObject object;
    object.id = id;
    object.name = name;
    object.kind = SceneObjectKind::Image;
    object.image = QStringLiteral("models/%1.json").arg(name);
    object.size = QVector2D(100.0F, 50.0F);
    return object;
}

/**
 * @brief 造一个非 image 对象。
 * @param id 对象 id。
 * @param kind 类型。
 * @return 对象。
 */
SceneObject otherObject(qint32 id, SceneObjectKind kind)
{
    SceneObject object;
    object.id = id;
    object.name = QStringLiteral("other%1").arg(id);
    object.kind = kind;
    return object;
}

/**
 * @brief 造一个 GIF 帧。
 * @param durationMs 时长（毫秒）。
 * @return 帧。
 */
TexFrame frameOf(qreal durationMs)
{
    TexFrame frame;
    frame.durationMs = durationMs;
    return frame;
}
}  // namespace

/**
 * @brief SceneGraph 单测。
 */
class SceneGraphTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 图层顺序与文档顺序一致，全局参数原样带出。
    void build_keepsDocumentOrder();

    /// @brief parent 的平移与缩放级联到子对象。
    void build_cascadesParentTransform();

    /// @brief 父对象不可见时子对象也被跳过；alpha 为 0 的对象跳过。
    void build_cascadesVisibility();

    /// @brief parent 成环时不会无限递归。
    void build_parentCycleTerminates();

    /// @brief 材质 blending 原文到混合模式的映射。
    void blendMode_mapping_data();
    void blendMode_mapping();

    /// @brief 图层的混合模式取材质第一个 pass。
    void build_takesBlendFromMaterial();

    /// @brief 粒子、文字、音频、光源、未识别对象、全屏层、渲染目标纹理与缺失模型都被跳过。
    void build_skipsUnsupportedObjects();

    /// @brief 粒子对象：preset → 材质 → 纹理 → `.tex-json` 帧数，缺件时逐条记录跳过原因。
    void build_loadsParticle();

    /// @brief 纹理名解析成资源路径。
    void texturePath_resolvesNames();

    /// @brief 模型带 `puppet` 时加载骨骼动画模型；模型缺失或损坏时退回静态图层。
    void build_loadsPuppet();
    void build_puppetFailureFallsBackToStatic();

    /// @brief 等比铺满投影：宽场景投到方形目标时左右对称裁掉，y 轴翻转为向下。
    void coverProjection_cropsCentered();

    /// @brief 纹理解码上限按 cover 缩放换算到场景坐标：宽高比不同时两轴都不小于输出帧。
    void coverTextureLimit_scalesWithCover();

    /// @brief GIF 帧按时长首尾循环，过短的帧时长按下限计。
    void animationFrame_loops();
};

void SceneGraphTest::build_keepsDocumentOrder()
{
    FakeAssets assets;
    assets.addLayer(QStringLiteral("a"), QStringLiteral("translucent"));
    assets.addLayer(QStringLiteral("b"), QStringLiteral("translucent"));
    assets.addLayer(QStringLiteral("c"), QStringLiteral("translucent"));
    SceneDocument document;
    document.general.orthogonalSize = QSize(1920, 1080);
    document.general.clearColor = QColor(10, 20, 30);
    document.objects = {imageObject(3, QStringLiteral("c")), imageObject(1, QStringLiteral("a")),
                        imageObject(2, QStringLiteral("b"))};

    const SceneGraph graph = scene::buildSceneGraph(document, assets.reader());
    QCOMPARE(graph.sceneSize, QSize(1920, 1080));
    QCOMPARE(graph.clearColor, QColor(10, 20, 30));
    QCOMPARE(graph.layers.size(), qsizetype{3});
    QCOMPARE(graph.layers.at(0).objectId, 3);
    QCOMPARE(graph.layers.at(1).objectId, 1);
    QCOMPARE(graph.layers.at(2).objectId, 2);
    QCOMPARE(graph.layers.at(0).texturePath, QStringLiteral("materials/c.tex"));
    QCOMPARE(graph.layers.at(0).size, QSizeF(100.0, 50.0));
    QVERIFY(graph.skipped.isEmpty());
}

void SceneGraphTest::build_cascadesParentTransform()
{
    FakeAssets assets;
    assets.addLayer(QStringLiteral("p"), QStringLiteral("translucent"));
    assets.addLayer(QStringLiteral("c"), QStringLiteral("translucent"));
    SceneObject parent = imageObject(1, QStringLiteral("p"));
    parent.origin = QVector3D(100.0F, 200.0F, 0.0F);
    parent.scale = QVector3D(2.0F, 3.0F, 1.0F);
    SceneObject child = imageObject(2, QStringLiteral("c"));
    child.origin = QVector3D(10.0F, 10.0F, 0.0F);
    child.parent = 1;
    // 子对象写在父对象前面：级联不依赖文档顺序
    SceneDocument document;
    document.objects = {child, parent};

    const SceneGraph graph = scene::buildSceneGraph(document, assets.reader());
    QCOMPARE(graph.layers.size(), qsizetype{2});
    const QVector3D childOrigin = graph.layers.at(0).transform.map(QVector3D());
    QVERIFY2(isNearVector(childOrigin, QVector3D(120.0F, 230.0F, 0.0F)),
             qPrintable(QStringLiteral("%1,%2").arg(childOrigin.x()).arg(childOrigin.y())));
    // 子对象的单位向量也被父对象缩放
    const QVector3D childX = graph.layers.at(0).transform.map(QVector3D(1.0F, 0.0F, 0.0F));
    QVERIFY(isNearVector(childX - childOrigin, QVector3D(2.0F, 0.0F, 0.0F)));
    QVERIFY(isNearVector(graph.layers.at(1).transform.map(QVector3D()),
                         QVector3D(100.0F, 200.0F, 0.0F)));

    // 旋转按弧度：绕 z 轴转 π/2，x 轴转到 y 轴
    SceneObject rotated = imageObject(3, QStringLiteral("p"));
    rotated.angles = QVector3D(0.0F, 0.0F, 1.5707963F);
    const QMatrix4x4 local = scene::localTransform(rotated);
    QVERIFY(isNearVector(local.map(QVector3D(1.0F, 0.0F, 0.0F)), QVector3D(0.0F, 1.0F, 0.0F)));
}

void SceneGraphTest::build_cascadesVisibility()
{
    FakeAssets assets;
    assets.addLayer(QStringLiteral("a"), QStringLiteral("translucent"));
    SceneObject hiddenParent = imageObject(1, QStringLiteral("a"));
    hiddenParent.visible = false;
    SceneObject child = imageObject(2, QStringLiteral("a"));
    child.parent = 1;
    SceneObject transparent = imageObject(3, QStringLiteral("a"));
    transparent.alpha = 0.0;
    SceneObject halfAlpha = imageObject(4, QStringLiteral("a"));
    halfAlpha.alpha = 0.5;
    halfAlpha.color = QColor(255, 0, 0);
    SceneDocument document;
    document.objects = {hiddenParent, child, transparent, halfAlpha};

    const SceneGraph graph = scene::buildSceneGraph(document, assets.reader());
    QCOMPARE(graph.layers.size(), qsizetype{1});
    QCOMPARE(graph.layers.at(0).objectId, 4);
    QCOMPARE(graph.layers.at(0).alpha, 0.5);
    QCOMPARE(graph.layers.at(0).color, QColor(255, 0, 0));
    QCOMPARE(graph.skipped.size(), qsizetype{3});
}

void SceneGraphTest::build_parentCycleTerminates()
{
    FakeAssets assets;
    assets.addLayer(QStringLiteral("a"), QStringLiteral("translucent"));
    SceneObject first = imageObject(1, QStringLiteral("a"));
    first.parent = 2;
    SceneObject second = imageObject(2, QStringLiteral("a"));
    second.parent = 1;
    SceneObject self = imageObject(3, QStringLiteral("a"));
    self.parent = 3;
    SceneDocument document;
    document.objects = {first, second, self};

    const SceneGraph graph = scene::buildSceneGraph(document, assets.reader());
    QCOMPARE(graph.layers.size(), qsizetype{3});
}

void SceneGraphTest::blendMode_mapping_data()
{
    QTest::addColumn<QString>("blending");
    QTest::addColumn<BlendMode>("expected");
    QTest::newRow("translucent") << QStringLiteral("translucent") << BlendMode::Translucent;
    QTest::newRow("additive") << QStringLiteral("additive") << BlendMode::Additive;
    QTest::newRow("normal") << QStringLiteral("normal") << BlendMode::Opaque;
    QTest::newRow("disabled") << QStringLiteral("disabled") << BlendMode::Opaque;
    QTest::newRow("upper case") << QStringLiteral(" Additive ") << BlendMode::Additive;
    QTest::newRow("unknown") << QStringLiteral("multiply") << BlendMode::Translucent;
    QTest::newRow("empty") << QString() << BlendMode::Translucent;
}

void SceneGraphTest::blendMode_mapping()
{
    QFETCH(QString, blending);
    QFETCH(BlendMode, expected);
    QCOMPARE(scene::blendModeFromMaterial(blending), expected);
}

void SceneGraphTest::build_takesBlendFromMaterial()
{
    FakeAssets assets;
    assets.addLayer(QStringLiteral("add"), QStringLiteral("additive"));
    assets.addLayer(QStringLiteral("opaque"), QStringLiteral("normal"));
    SceneDocument document;
    document.objects = {imageObject(1, QStringLiteral("add")),
                        imageObject(2, QStringLiteral("opaque"))};

    const SceneGraph graph = scene::buildSceneGraph(document, assets.reader());
    QCOMPARE(graph.layers.size(), qsizetype{2});
    QCOMPARE(graph.layers.at(0).blend, BlendMode::Additive);
    QCOMPARE(graph.layers.at(1).blend, BlendMode::Opaque);
}

void SceneGraphTest::build_skipsUnsupportedObjects()
{
    FakeAssets assets;
    assets.addLayer(QStringLiteral("ok"), QStringLiteral("translucent"));
    assets.put(QStringLiteral("models/full.json"),
               R"({"material":"materials/ok.json","fullscreen":true,"passthrough":true})");
    assets.put(QStringLiteral("models/rt.json"), R"({"material":"materials/rt.json"})");
    assets.put(QStringLiteral("materials/rt.json"),
               R"({"passes":[{"shader":"passthrough","textures":["_rt_FullFrameBuffer"]}]})");
    assets.put(QStringLiteral("models/bad.json"), "{not json");

    SceneObject withEffect = imageObject(10, QStringLiteral("ok"));
    my_dock::wallpaper::format::SceneEffect effect;
    effect.file = QStringLiteral("effects/shake/effect.json");
    withEffect.effects.append(effect);

    SceneDocument document;
    document.objects = {
        otherObject(1, SceneObjectKind::Particle), otherObject(2, SceneObjectKind::Text),
        otherObject(3, SceneObjectKind::Sound),    otherObject(4, SceneObjectKind::Light),
        otherObject(5, SceneObjectKind::Unknown),  imageObject(6, QStringLiteral("full")),
        imageObject(7, QStringLiteral("rt")),      imageObject(8, QStringLiteral("missing")),
        imageObject(9, QStringLiteral("bad")),     withEffect};

    const SceneGraph graph = scene::buildSceneGraph(document, assets.reader());
    QCOMPARE(graph.layers.size(), qsizetype{1});
    QCOMPARE(graph.layers.at(0).objectId, 10);
    // effect 链不执行，但标记出来供日志与诊断使用
    QVERIFY(graph.layers.at(0).hasEffects);
    QCOMPARE(graph.skipped.size(), qsizetype{9});
    for (qint32 id = 1; id <= 9; ++id)
    {
        const QString prefix = QStringLiteral("#%1 ").arg(id);
        bool found = false;
        for (const QString& line : graph.skipped)
        {
            found = found || line.startsWith(prefix);
        }
        QVERIFY2(found, qPrintable(prefix));
    }

    // 没有读取回调时所有图层都缺模型
    const SceneGraph empty = scene::buildSceneGraph(document, AssetReader());
    QVERIFY(empty.layers.isEmpty());
}

void SceneGraphTest::build_loadsParticle()
{
    FakeAssets assets;
    assets.put(QStringLiteral("particles/p.leaf.json"),
               R"({"material":"materials/p.particle.json","maxcount":4,
                   "emitter":[{"name":"sphererandom","rate":1}],
                   "renderer":[{"name":"sprite"}]})");
    assets.put(QStringLiteral("materials/p.particle.json"),
               R"({"passes":[{"shader":"genericparticle","blending":"additive",
                              "textures":["p"]}]})");
    assets.put(QStringLiteral("materials/p.tex-json"),
               R"({"spritesheetsequences":[{"frames":5}]})");

    my_dock::wallpaper::format::SceneObject particle;
    particle.id = 20;
    particle.kind = my_dock::wallpaper::format::SceneObjectKind::Particle;
    particle.particle = QStringLiteral("particles/p.leaf.json");
    my_dock::wallpaper::format::SceneObject missingPreset = particle;
    missingPreset.id = 21;
    missingPreset.particle = QStringLiteral("particles/missing.json");
    my_dock::wallpaper::format::SceneObject badPreset = particle;
    badPreset.id = 22;
    badPreset.particle = QStringLiteral("particles/bad.json");
    assets.put(QStringLiteral("particles/bad.json"), "{not json");
    // instanceoverride：alpha 与对象自身透明度相乘，其余倍率原样传到图层
    my_dock::wallpaper::format::SceneObject overridden = particle;
    overridden.id = 23;
    overridden.alpha = 0.5;
    overridden.particleInstance.alpha = 0.82;
    overridden.particleInstance.size = 5.0;

    SceneDocument document;
    document.objects = {particle, missingPreset, badPreset, overridden};
    const SceneGraph graph = scene::buildSceneGraph(document, assets.reader());

    QCOMPARE(graph.layers.size(), qsizetype{2});
    const SceneLayer& layer = graph.layers.constFirst();
    QCOMPARE(layer.objectId, 20);
    QVERIFY(layer.particle != nullptr);
    QCOMPARE(layer.particle->maxCount, 4);
    QCOMPARE(layer.texturePath, QStringLiteral("materials/p.tex"));
    QCOMPARE(layer.spriteFrames, 5);
    QCOMPARE(layer.blend, BlendMode::Additive);
    QCOMPARE(graph.skipped.size(), qsizetype{2});
    QVERIFY(graph.skipped.at(0).contains(QStringLiteral("粒子 preset 缺失")));
    QVERIFY(graph.skipped.at(1).contains(QStringLiteral("粒子 preset 无法解析")));

    const SceneLayer& overriddenLayer = graph.layers.at(1);
    QCOMPARE(overriddenLayer.objectId, 23);
    // 0.5（对象 alpha）× 0.82（instanceoverride.alpha）
    QVERIFY(qFuzzyCompare(overriddenLayer.alpha, 0.41));
    QCOMPARE(overriddenLayer.particleInstance.size, 5.0);
    QCOMPARE(overriddenLayer.particleInstance.count, 1.0);
}

void SceneGraphTest::texturePath_resolvesNames()
{
    QCOMPARE(scene::texturePathForName(QStringLiteral("1")), QStringLiteral("materials/1.tex"));
    QCOMPARE(scene::texturePathForName(QStringLiteral("masks/m")),
             QStringLiteral("materials/masks/m.tex"));
    QCOMPARE(scene::texturePathForName(QStringLiteral("materials/x.TEX")),
             QStringLiteral("materials/x.TEX"));
    QVERIFY(scene::texturePathForName(QStringLiteral("_rt_FullFrameBuffer")).isEmpty());
    QVERIFY(scene::texturePathForName(QStringLiteral("  ")).isEmpty());
}

void SceneGraphTest::build_loadsPuppet()
{
    FakeAssets assets;
    assets.addLayer(QStringLiteral("pup"), QStringLiteral("normal"),
                    QStringLiteral("models/pup_puppet.mdl"));
    assets.put(QStringLiteral("models/pup_puppet.mdl"), makeMdlBytes(MdlSpec{}));
    SceneDocument document;
    document.objects = {imageObject(1, QStringLiteral("pup"))};
    const SceneGraph graph = scene::buildSceneGraph(document, assets.reader());
    QCOMPARE(graph.layers.size(), qsizetype{1});
    const scene::SceneLayer& layer = graph.layers.constFirst();
    QVERIFY(layer.puppet != nullptr);
    QCOMPARE(layer.puppet->vertices.size(), qsizetype{2});
    QCOMPARE(layer.puppet->bones.size(), qsizetype{1});
    QCOMPARE(layer.puppet->animations.size(), qsizetype{1});
}

void SceneGraphTest::build_puppetFailureFallsBackToStatic()
{
    // 模型引用的 puppet 文件不存在：图层本身仍要画出来（静态贴图），只是没有骨骼动画
    FakeAssets missing;
    missing.addLayer(QStringLiteral("pup"), QStringLiteral("normal"),
                     QStringLiteral("models/nope_puppet.mdl"));
    SceneDocument document;
    document.objects = {imageObject(1, QStringLiteral("pup"))};
    const SceneGraph graph = scene::buildSceneGraph(document, missing.reader());
    QCOMPARE(graph.layers.size(), qsizetype{1});
    QVERIFY(graph.layers.constFirst().puppet == nullptr);

    // puppet 文件损坏：同样退回静态
    FakeAssets broken;
    broken.addLayer(QStringLiteral("pup"), QStringLiteral("normal"),
                    QStringLiteral("models/pup_puppet.mdl"));
    broken.put(QStringLiteral("models/pup_puppet.mdl"), QByteArrayLiteral("MDLV0023broken"));
    const SceneGraph brokenGraph = scene::buildSceneGraph(document, broken.reader());
    QCOMPARE(brokenGraph.layers.size(), qsizetype{1});
    QVERIFY(brokenGraph.layers.constFirst().puppet == nullptr);
}

void SceneGraphTest::coverProjection_cropsCentered()
{
    // 4:2 的场景投到 1:1 目标：按高度铺满，可见区域 x 为 1..3
    const QMatrix4x4 projection = scene::coverProjection(QSizeF(4.0, 2.0), QSize(100, 100));
    const QVector4D topLeft = projection.map(QVector4D(1.0F, 2.0F, 0.0F, 1.0F));
    const QVector4D bottomRight = projection.map(QVector4D(3.0F, 0.0F, 0.0F, 1.0F));
    const QVector4D center = projection.map(QVector4D(2.0F, 1.0F, 0.0F, 1.0F));
    QVERIFY(qAbs(topLeft.x() + 1.0F) <= kEpsilon);
    QVERIFY(qAbs(topLeft.y() + 1.0F) <= kEpsilon);  // 场景顶边 → 裁剪空间 y = -1（向下）
    QVERIFY(qAbs(bottomRight.x() - 1.0F) <= kEpsilon);
    QVERIFY(qAbs(bottomRight.y() - 1.0F) <= kEpsilon);
    QVERIFY(qAbs(center.x()) <= kEpsilon && qAbs(center.y()) <= kEpsilon);

    // 窄场景投到宽目标：按宽度铺满，上下裁掉
    const QMatrix4x4 tall = scene::coverProjection(QSizeF(2.0, 4.0), QSize(200, 100));
    const QVector4D left = tall.map(QVector4D(0.0F, 2.0F, 0.0F, 1.0F));
    const QVector4D top = tall.map(QVector4D(1.0F, 2.5F, 0.0F, 1.0F));
    QVERIFY(qAbs(left.x() + 1.0F) <= kEpsilon);
    QVERIFY(qAbs(top.y() + 1.0F) <= kEpsilon);

    QVERIFY(scene::coverProjection(QSizeF(), QSize(10, 10)).isIdentity());
    QVERIFY(scene::coverProjection(QSizeF(10.0, 10.0), QSize()).isIdentity());
}

void SceneGraphTest::coverTextureLimit_scalesWithCover()
{
    // 宽高比一致：上限不变
    QCOMPARE(scene::coverTextureLimit(QSizeF(16.0, 9.0), QSize(2560, 1440)), QSize(2560, 1440));
    // 4:3 的场景铺满 16:9 的输出：按宽度放大 1.6 倍，全屏图层的四边形是 2560×1920
    QCOMPARE(scene::coverTextureLimit(QSizeF(1600.0, 1200.0), QSize(2560, 1440)),
             QSize(2560, 1920));
    // 窄场景铺到宽输出：按高度放大，宽度方向超出输出帧
    QCOMPARE(scene::coverTextureLimit(QSizeF(200.0, 400.0), QSize(200, 100)), QSize(200, 400));
    // 场景比输出还小（cover 仍会放大到铺满）：上限跟着换算，横向超出一倍
    QCOMPARE(scene::coverTextureLimit(QSizeF(4.0, 2.0), QSize(100, 100)), QSize(200, 100));
    QCOMPARE(scene::coverTextureLimit(QSizeF(1.0, 1.0), QSize(16384, 16384)),
             QSize(kMaxTextureEdge, kMaxTextureEdge));
    // 没有构图尺寸时无法换算，原样返回上限；上限为空时保持「不限制」
    QCOMPARE(scene::coverTextureLimit(QSizeF(), QSize(10, 10)), QSize(10, 10));
    QVERIFY(scene::coverTextureLimit(QSizeF(4.0, 4.0), QSize()).isEmpty());
}

void SceneGraphTest::animationFrame_loops()
{
    const QList<TexFrame> frames{frameOf(100.0), frameOf(200.0), frameOf(0.0)};
    // 第 3 帧时长 0，按下限 kMinAnimationFrameMs 计；总时长 320 毫秒
    QCOMPARE(scene::animationFrameIndex(frames, 0), qsizetype{0});
    QCOMPARE(scene::animationFrameIndex(frames, 99), qsizetype{0});
    QCOMPARE(scene::animationFrameIndex(frames, 100), qsizetype{1});
    QCOMPARE(scene::animationFrameIndex(frames, 299), qsizetype{1});
    QCOMPARE(scene::animationFrameIndex(frames, 300), qsizetype{2});
    QCOMPARE(scene::animationFrameIndex(frames, 320), qsizetype{0});
    QCOMPARE(scene::animationFrameIndex(frames, 320 + 150), qsizetype{1});
    QCOMPARE(scene::animationFrameIndex(frames, -50), qsizetype{0});
    QCOMPARE(scene::animationFrameIndex({}, 10), qsizetype{-1});
}

QTEST_GUILESS_MAIN(SceneGraphTest)

#include "tst_scenegraph.moc"
