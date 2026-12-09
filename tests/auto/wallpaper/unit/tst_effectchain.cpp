/**
 * @file   tst_effectchain.cpp
 * @brief  effect 链规划单测：纹理槽来源、FBO 与 pass 校验、combo / uniform 覆盖、上限与缓存。
 *
 * @details
 * 用例在内存里拼 effect.json、材质与着色器，经一个按路径返回字节的回调交给 `planEffect()`：
 * - 资源表就是包内相对路径到内容的映射，读不到的路径按缺失处理；
 * - 断言看的是规划结果：pass 数、输出目标、纹理槽来源、解析后的 combo 与 uniform 块初值；
 * - 失败路径断言返回 nullopt 且失败原因里带给定片段；
 * - 缓存用例改写缓存里的内容再规划一次，确认第二次没有重新翻译。
 */
#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QTest>
#include <cstring>
#include <optional>

#include "wallpaper/common/shader/ShaderSource.hpp"
#include "wallpaper/scene/EffectChain.hpp"
#include "wallpaper/scene/SceneGraph.hpp"

using my_dock::wallpaper::format::SceneEffect;
using my_dock::wallpaper::rhi::kMaxTextureSlots;
using my_dock::wallpaper::scene::AssetReader;
using my_dock::wallpaper::scene::EffectInputKind;
using my_dock::wallpaper::scene::EffectPlan;
using my_dock::wallpaper::scene::kMaxEffectFbos;
using my_dock::wallpaper::scene::kMaxEffectFboScale;
using my_dock::wallpaper::scene::kMaxEffectPasses;
using my_dock::wallpaper::scene::planEffect;
using my_dock::wallpaper::scene::programCacheKey;
using my_dock::wallpaper::scene::WeProgramCache;
using my_dock::wallpaper::scene::WeUniform;

namespace
{
/// 资源表：包内相对路径 → 内容。
using Files = QHash<QString, QByteArray>;

/**
 * @brief 生成读资源的回调。
 * @param files 资源表。
 * @param reads 读取次数统计（路径 → 次数），可为 nullptr。
 * @return 回调；表里没有的路径返回 nullopt。
 */
AssetReader readerFor(const Files& files, QHash<QString, qint32>* reads = nullptr)
{
    return [&files, reads](const QString& path) -> std::optional<QByteArray>
    {
        if (reads != nullptr)
        {
            reads->insert(path, reads->value(path) + 1);
        }
        const auto found = files.constFind(path);
        if (found == files.constEnd())
        {
            return std::nullopt;
        }
        return *found;
    };
}

/**
 * @brief 生成 effect.json。
 * @param passes pass 数组的 JSON 文本（元素之间带逗号）。
 * @param fbos FBO 数组的 JSON 文本，可为空。
 * @return 字节。
 */
QByteArray effectDocument(const QByteArray& passes, const QByteArray& fbos = QByteArray())
{
    return QByteArrayLiteral("{\"name\":\"demo\",\"passes\":[") + passes +
           QByteArrayLiteral("],\"fbos\":[") + fbos + QByteArrayLiteral("]}");
}

/**
 * @brief 生成只有一个 pass 的材质 json。
 * @param pass pass 对象的 JSON 文本。
 * @return 字节。
 */
QByteArray materialDocument(const QByteArray& pass)
{
    return QByteArrayLiteral("{\"passes\":[") + pass + QByteArrayLiteral("]}");
}

/**
 * @brief 只写裁剪坐标与 varying 的顶点着色器。
 * @return 源码。
 */
QByteArray plainVertex()
{
    return QByteArrayLiteral(
        "attribute vec2 a_Position;\n"
        "varying vec2 v_TexCoord;\n"
        "void main()\n"
        "{\n"
        "    gl_Position = vec4(a_Position, 0.0, 1.0);\n"
        "    v_TexCoord = a_Position;\n"
        "}\n");
}

/**
 * @brief 采样一个纹理、带颜色与速度 uniform 的片元着色器。
 * @return 源码。
 */
QByteArray texturedFragment()
{
    return QByteArrayLiteral(
        "uniform sampler2D g_Texture0; // {\"material\": \"previous\", \"combo\": "
        "\"HAS_TEXTURE\"}\n"
        "uniform vec4 g_Tint; // {\"material\": \"tint\", \"default\": \"1 1 1 1\"}\n"
        "uniform float g_Speed; // {\"material\": \"speed\", \"default\": 1.5}\n"
        "varying vec2 v_TexCoord;\n"
        "void main()\n"
        "{\n"
        "    gl_FragColor = texSample2D(g_Texture0, v_TexCoord) * g_Tint * g_Speed;\n"
        "}\n");
}

/**
 * @brief 采样两个纹理的片元着色器（第二个槽带默认纹理）。
 * @return 源码。
 */
QByteArray twoTextureFragment()
{
    return QByteArrayLiteral(
        "uniform sampler2D g_Texture0; // {\"material\": \"previous\", \"combo\": "
        "\"HAS_TEXTURE\"}\n"
        "uniform sampler2D g_Texture1; // {\"default\": \"util/mask\", \"combo\": \"HAS_MASK\"}\n"
        "varying vec2 v_TexCoord;\n"
        "void main()\n"
        "{\n"
        "    gl_FragColor = texSample2D(g_Texture0, v_TexCoord) +\n"
        "                   texSample2D(g_Texture1, v_TexCoord);\n"
        "}\n");
}

/**
 * @brief 引用 `g_Time` 的片元着色器。
 * @return 源码。
 */
QByteArray timedFragment()
{
    return QByteArrayLiteral(
        "uniform float g_Time;\n"
        "void main()\n"
        "{\n"
        "    gl_FragColor = vec4(g_Time);\n"
        "}\n");
}

/**
 * @brief 建一张最小资源表。
 * @param effect effect.json。
 * @param material 材质 json。
 * @param fragment 片元着色器。
 * @param shader 材质引用的着色器名。
 * @return 资源表。
 */
Files baseFiles(const QByteArray& effect, const QByteArray& material, const QByteArray& fragment,
                const QString& shader = QStringLiteral("demo"))
{
    return Files{{QStringLiteral("effects/demo/effect.json"), effect},
                 {QStringLiteral("materials/demo.json"), material},
                 {QStringLiteral("shaders/%1.vert").arg(shader), plainVertex()},
                 {QStringLiteral("shaders/%1.frag").arg(shader), fragment}};
}

/**
 * @brief 造一个场景对象上的 effect。
 * @param passes pass 覆盖参数的数组；为空时按 effect json 的 pass 顺序执行。
 * @param id effect id。
 * @return effect。
 */
SceneEffect makeEffect(const QJsonArray& passes = QJsonArray(), qint32 id = 7)
{
    SceneEffect effect;
    effect.file = QStringLiteral("effects/demo/effect.json");
    effect.id = id;
    effect.passesList = passes;
    return effect;
}

/**
 * @brief 从规划结果里按名字取 uniform。
 * @param plan 规划结果。
 * @param name uniform 名。
 * @param pass pass 下标。
 * @return 成员；没有返回 nullptr。
 */
const WeUniform* findUniform(const EffectPlan& plan, const QString& name, qsizetype pass = 0)
{
    if (pass >= plan.passes.size())
    {
        return nullptr;
    }
    for (const WeUniform& uniform : plan.passes.at(pass).program.uniforms)
    {
        if (uniform.name == name)
        {
            return &uniform;
        }
    }
    return nullptr;
}

/**
 * @brief 从 uniform 块里读一个 float。
 * @param block 块字节。
 * @param offset 偏移。
 * @return 读到的值；越界返回 0。
 */
qreal readFloat(const QByteArray& block, qint32 offset)
{
    float value = 0.0F;
    if (offset < 0 || qint64{offset} + static_cast<qint64>(sizeof(value)) > block.size())
    {
        return 0.0;
    }
    std::memcpy(&value, block.constData() + offset, sizeof(value));
    return value;
}

/**
 * @brief 断言两个浮点数在单精度容差内相等。
 * @param actual 实际值（uniform 块里是 32 位单精度）。
 * @param expected 期望值。
 */
void verifyNear(qreal actual, qreal expected)
{
    QVERIFY2(qAbs(actual - expected) < 1e-6,
             qPrintable(QStringLiteral("数值不符：%1 != %2").arg(actual).arg(expected)));
}

/**
 * @brief 断言规划失败。
 * @param effect 场景对象上的 effect。
 * @param files 资源表。
 * @param expectedFragment 失败原因里必须出现的片段。
 */
void verifyPlanFails(const SceneEffect& effect, const Files& files, const QString& expectedFragment)
{
    QString error;
    QVERIFY2(!planEffect(effect, readerFor(files), nullptr, &error).has_value(), "本应失败");
    QVERIFY2(error.contains(expectedFragment),
             qPrintable(QStringLiteral("失败原因不符：%1").arg(error)));
}
}  // namespace

/**
 * @brief effect 链规划用例。
 */
class EffectChainTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 单 pass：槽 0 取链上当前输出，uniform 默认值写进块。
    void plan_singlePass();
    /// @brief 纹理槽来源：`previous`、声明的 FBO、显式纹理名（带目录回退候选）。
    void plan_bindSources();
    /// @brief 场景对象的覆盖：combo、常量、`textures` 里的 null 不覆盖。
    void plan_sceneOverrides();
    /// @brief 槽 0 未显式绑定取链上输出，其余槽取采样器注解的默认纹理。
    void plan_defaultTexture();
    /// @brief pass 数、FBO 数、FBO 缩放与 FBO 名都按上限校验。
    void plan_limits_fail();
    /// @brief 引用未声明的渲染目标、读写同一目标、绑定槽越界都失败。
    void plan_targetErrors_fail();
    /// @brief effect / 材质 / 着色器缺失或无法解析都失败。
    void plan_missingAssets_fail();
    /// @brief 缓存命中：同一缓存键只翻译一次。
    void plan_cacheReusesProgram();
    /// @brief 失败也进缓存：源改好前不会重新翻译。
    void plan_cacheReusesFailure();
    /// @brief `usesTime` 按所有 pass 聚合。
    void plan_usesTime();
};

void EffectChainTest::plan_singlePass()
{
    const QByteArray effect =
        effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\"}"));
    const QByteArray material = materialDocument(QByteArrayLiteral("{\"shader\":\"demo\"}"));
    const Files files = baseFiles(effect, material, texturedFragment());
    const SceneEffect sceneEffect = makeEffect();

    QString error;
    const std::optional<EffectPlan> plan =
        planEffect(sceneEffect, readerFor(files), nullptr, &error);
    QVERIFY2(plan.has_value(), qPrintable(error));
    QCOMPARE(plan->id, 7);
    QCOMPARE(plan->file, QStringLiteral("effects/demo/effect.json"));
    QVERIFY(plan->fbos.isEmpty());
    QCOMPARE(plan->passes.size(), 1);
    QVERIFY(!plan->usesTime);

    const auto& pass = plan->passes.at(0);
    QVERIFY(pass.target.isEmpty());
    QCOMPARE(pass.program.program.textureSlotCount, 1);
    // 槽 0 没有显式绑定，取链上当前输出；其余槽不绑定
    QCOMPARE(pass.inputs[0].kind, EffectInputKind::Current);
    QCOMPARE(pass.inputs[1].kind, EffectInputKind::None);
    // combo 只有采样器注解那一条：槽 0 没绑定纹理，按未给出置 0
    QCOMPARE(pass.program.combos.size(), 1);
    QCOMPARE(pass.program.combos.value(QStringLiteral("HAS_TEXTURE")), 0);

    // uniform 块初值：默认值已写入，内置量留空
    QCOMPARE(pass.baseUniforms.size(), pass.program.program.uniformBlockBytes);
    const WeUniform* speed = findUniform(*plan, QStringLiteral("g_Speed"));
    const WeUniform* tint = findUniform(*plan, QStringLiteral("g_Tint"));
    QVERIFY(speed != nullptr);
    QVERIFY(tint != nullptr);
    QCOMPARE(speed->defaults, QList<qreal>{1.5});
    QCOMPARE(readFloat(pass.baseUniforms, speed->offset), 1.5);
    QCOMPARE(readFloat(pass.baseUniforms, tint->offset), 1.0);
    QCOMPARE(readFloat(pass.baseUniforms, tint->offset + 12), 1.0);
}

void EffectChainTest::plan_bindSources()
{
    const QByteArray effect = effectDocument(
        QByteArrayLiteral("{\"material\":\"materials/demo.json\",\"target\":\"_rt_Half\","
                          "\"bind\":[{\"name\":\"previous\",\"index\":0}]},"
                          "{\"material\":\"materials/demo.json\","
                          "\"bind\":[{\"name\":\"_rt_Half\",\"index\":0},"
                          "{\"name\":\"1\",\"index\":1}]}"),
        QByteArrayLiteral("{\"name\":\"_rt_Half\",\"scale\":2}"));
    const Files files = baseFiles(
        effect, materialDocument(QByteArrayLiteral("{\"shader\":\"demo\"}")), twoTextureFragment());

    QString error;
    const std::optional<EffectPlan> plan =
        planEffect(makeEffect(), readerFor(files), nullptr, &error);
    QVERIFY2(plan.has_value(), qPrintable(error));
    QCOMPARE(plan->fbos.size(), 1);
    QCOMPARE(plan->fbos.at(0).name, QStringLiteral("_rt_Half"));
    QCOMPARE(plan->fbos.at(0).scale, 2);

    const auto& first = plan->passes.at(0);
    QCOMPARE(first.target, QStringLiteral("_rt_Half"));
    QCOMPARE(first.inputs[0].kind, EffectInputKind::Previous);
    // 槽 1 没绑定，取采样器注解的默认纹理
    QCOMPARE(first.inputs[1].kind, EffectInputKind::Asset);
    QCOMPARE(first.inputs[1].assetPaths.constFirst(), QStringLiteral("materials/util/mask.tex"));

    const auto& second = plan->passes.at(1);
    QVERIFY(second.target.isEmpty());
    QCOMPARE(second.inputs[0].kind, EffectInputKind::Fbo);
    QCOMPARE(second.inputs[0].fbo, QStringLiteral("_rt_Half"));
    // 显式纹理名解析成资源，带 effect 目录回退候选
    QCOMPARE(second.inputs[1].kind, EffectInputKind::Asset);
    QCOMPARE(second.inputs[1].assetPaths,
             QStringList({QStringLiteral("materials/1.tex"),
                          QStringLiteral("effects/demo/materials/1.tex")}));
    // 槽 0 绑定 FBO、槽 1 绑定纹理，两条采样器 combo 都置 1
    QCOMPARE(second.program.combos.value(QStringLiteral("HAS_TEXTURE")), 1);
    QCOMPARE(second.program.combos.value(QStringLiteral("HAS_MASK")), 1);
}

void EffectChainTest::plan_sceneOverrides()
{
    const QByteArray effect =
        effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\"}"));
    const QByteArray material = materialDocument(QByteArrayLiteral(
        "{\"shader\":\"demo\",\"combos\":{\"MODE\":2},"
        "\"textures\":[\"1\"],"
        "\"constantshadervalues\":{\"speed\":3.0,\"tint\":\"0.1 0.2 0.3 0.4\"}}"));
    const Files files = baseFiles(effect, material, texturedFragment());

    // 场景对象覆盖：combo 与常量优先，`textures` 里的 null 表示该槽不覆盖
    const QJsonArray passes{QJsonObject{
        {QStringLiteral("textures"), QJsonArray{QJsonValue(), QStringLiteral("2")}},
        {QStringLiteral("combos"), QJsonObject{{QStringLiteral("MODE"), 5}}},
        {QStringLiteral("constantshadervalues"), QJsonObject{{QStringLiteral("speed"), 4.0}}}}};

    QString error;
    const std::optional<EffectPlan> plan =
        planEffect(makeEffect(passes), readerFor(files), nullptr, &error);
    QVERIFY2(plan.has_value(), qPrintable(error));
    const auto& pass = plan->passes.at(0);
    QCOMPARE(pass.program.combos.value(QStringLiteral("MODE")), 5);
    // 槽 0 的 null 不覆盖材质里的纹理名
    QCOMPARE(pass.inputs[0].kind, EffectInputKind::Asset);
    QCOMPARE(pass.inputs[0].assetPaths.constFirst(), QStringLiteral("materials/1.tex"));

    // uniform 优先级：场景常量 > 材质常量 > 注解默认值
    const WeUniform* speed = findUniform(*plan, QStringLiteral("g_Speed"));
    const WeUniform* tint = findUniform(*plan, QStringLiteral("g_Tint"));
    QVERIFY(speed != nullptr);
    QVERIFY(tint != nullptr);
    verifyNear(readFloat(pass.baseUniforms, speed->offset), 4.0);
    verifyNear(readFloat(pass.baseUniforms, tint->offset), 0.1);
    verifyNear(readFloat(pass.baseUniforms, tint->offset + 4), 0.2);
    verifyNear(readFloat(pass.baseUniforms, tint->offset + 8), 0.3);
    verifyNear(readFloat(pass.baseUniforms, tint->offset + 12), 0.4);
}

void EffectChainTest::plan_defaultTexture()
{
    const QByteArray effect =
        effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\"}"));
    const Files files = baseFiles(
        effect, materialDocument(QByteArrayLiteral("{\"shader\":\"demo\"}")), twoTextureFragment());

    QString error;
    const std::optional<EffectPlan> plan =
        planEffect(makeEffect(), readerFor(files), nullptr, &error);
    QVERIFY2(plan.has_value(), qPrintable(error));
    const auto& pass = plan->passes.at(0);
    QCOMPARE(pass.inputs[0].kind, EffectInputKind::Current);
    // 槽 1 没有显式绑定，取采样器注解的默认纹理
    QCOMPARE(pass.inputs[1].kind, EffectInputKind::Asset);
    QCOMPARE(pass.inputs[1].assetPaths.constFirst(), QStringLiteral("materials/util/mask.tex"));
    // 槽 1 的 combo 在未显式绑定且没人给值时置 0
    QCOMPARE(pass.program.combos.value(QStringLiteral("HAS_MASK")), 0);
}

void EffectChainTest::plan_limits_fail()
{
    QByteArray manyPasses;
    for (qint32 index = 0; index <= kMaxEffectPasses; ++index)
    {
        if (index > 0)
        {
            manyPasses += ',';
        }
        manyPasses += "{\"material\":\"materials/demo.json\"}";
    }
    verifyPlanFails(makeEffect(),
                    Files{{QStringLiteral("effects/demo/effect.json"), effectDocument(manyPasses)}},
                    QStringLiteral("effect 的 pass 超过"));

    QByteArray manyFbos;
    for (qint32 index = 0; index <= kMaxEffectFbos; ++index)
    {
        if (index > 0)
        {
            manyFbos += ',';
        }
        manyFbos += QByteArrayLiteral("{\"name\":\"_rt_") + QByteArray::number(index) +
                    QByteArrayLiteral("\"}");
    }
    verifyPlanFails(
        makeEffect(),
        Files{{QStringLiteral("effects/demo/effect.json"),
               effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\"}"),
                              manyFbos)}},
        QStringLiteral("effect 的 FBO 超过"));

    const QByteArray onePass = QByteArrayLiteral("{\"material\":\"materials/demo.json\"}");
    verifyPlanFails(makeEffect(),
                    Files{{QStringLiteral("effects/demo/effect.json"),
                           effectDocument(onePass, QByteArrayLiteral("{\"name\":\"_rt_Half\","
                                                                     "\"scale\":") +
                                                       QByteArray::number(kMaxEffectFboScale + 1) +
                                                       QByteArrayLiteral("}"))}},
                    QStringLiteral("缩小倍数非法"));
    verifyPlanFails(
        makeEffect(),
        Files{{QStringLiteral("effects/demo/effect.json"),
               effectDocument(onePass, QByteArrayLiteral("{\"name\":\"half\",\"scale\":1}"))}},
        QStringLiteral("FBO 名非法或重复"));
    verifyPlanFails(makeEffect(),
                    Files{{QStringLiteral("effects/demo/effect.json"),
                           effectDocument(onePass, QByteArrayLiteral("{\"name\":\"_rt_A\"},"
                                                                     "{\"name\":\"_rt_A\"}"))}},
                    QStringLiteral("FBO 名非法或重复"));
}

void EffectChainTest::plan_targetErrors_fail()
{
    const QByteArray material = materialDocument(QByteArrayLiteral("{\"shader\":\"demo\"}"));

    // 输出目标必须在 fbos 里声明
    verifyPlanFails(
        makeEffect(),
        baseFiles(effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\","
                                                   "\"target\":\"_rt_Missing\"}")),
                  material, texturedFragment()),
        QStringLiteral("输出目标未声明"));
    // pass 同时读写同一个目标
    verifyPlanFails(
        makeEffect(),
        baseFiles(effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\","
                                                   "\"target\":\"_rt_A\","
                                                   "\"bind\":[{\"name\":\"_rt_A\",\"index\":0}]}"),
                                 QByteArrayLiteral("{\"name\":\"_rt_A\"}")),
                  material, texturedFragment()),
        QStringLiteral("读写同一个渲染目标"));
    // 绑定的纹理槽号越界
    verifyPlanFails(makeEffect(),
                    baseFiles(effectDocument(QByteArrayLiteral(
                                  "{\"material\":\"materials/demo.json\","
                                  "\"bind\":[{\"name\":\"previous\",\"index\":8}]}")),
                              material, texturedFragment()),
                    QStringLiteral("绑定的纹理槽越界"));
    // 上一个 pass 写同一个 FBO 时，槽 0 的 Current 就是该 FBO 的纹理：反馈回路要判失败
    verifyPlanFails(
        makeEffect(),
        baseFiles(effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\","
                                                   "\"target\":\"_rt_A\"},") +
                                     QByteArrayLiteral("{\"material\":\"materials/demo.json\","
                                                       "\"target\":\"_rt_A\"}"),
                                 QByteArrayLiteral("{\"name\":\"_rt_A\"}")),
                  material, texturedFragment()),
        QStringLiteral("读写同一个渲染目标"));
    QCOMPARE(kMaxTextureSlots, 8);
}

void EffectChainTest::plan_missingAssets_fail()
{
    // 没有资源读取回调
    QString error;
    QVERIFY2(!planEffect(makeEffect(), AssetReader(), nullptr, &error).has_value(), "本应失败");
    QVERIFY2(error.contains("没有资源读取回调"), qPrintable(error));

    verifyPlanFails(makeEffect(), Files(), QStringLiteral("effect 缺失"));
    verifyPlanFails(
        makeEffect(),
        Files{{QStringLiteral("effects/demo/effect.json"), QByteArrayLiteral("not json")}},
        QStringLiteral("effect 无法解析"));
    verifyPlanFails(
        makeEffect(),
        Files{{QStringLiteral("effects/demo/effect.json"), QByteArrayLiteral("{\"passes\":[]}")}},
        QStringLiteral("effect 没有 pass"));
    // 没有 material 的 pass（如 `command: copy`）不支持
    verifyPlanFails(makeEffect(),
                    Files{{QStringLiteral("effects/demo/effect.json"),
                           effectDocument(QByteArrayLiteral("{\"command\":\"copy\"}"))}},
                    QStringLiteral("不是材质 pass"));

    const QByteArray missingMaterial =
        effectDocument(QByteArrayLiteral("{\"material\":\"materials/missing.json\"}"));
    verifyPlanFails(makeEffect(),
                    Files{{QStringLiteral("effects/demo/effect.json"), missingMaterial}},
                    QStringLiteral("材质缺失"));

    const QByteArray demoEffect =
        effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\"}"));
    verifyPlanFails(makeEffect(),
                    baseFiles(demoEffect, materialDocument(QByteArrayLiteral("{\"shader\":\"\"}")),
                              texturedFragment()),
                    QStringLiteral("材质没有 shader"));

    // 材质引用的着色器文件不存在
    verifyPlanFails(makeEffect(),
                    Files{{QStringLiteral("effects/demo/effect.json"), demoEffect},
                          {QStringLiteral("materials/demo.json"),
                           materialDocument(QByteArrayLiteral("{\"shader\":\"ghost\"}"))}},
                    QStringLiteral("着色器缺失"));

    // 着色器里的 #include 找不到
    verifyPlanFails(
        makeEffect(),
        baseFiles(demoEffect, materialDocument(QByteArrayLiteral("{\"shader\":\"demo\"}")),
                  QByteArrayLiteral("#include \"nope\"\nvoid main()\n{\n    gl_FragColor = "
                                    "vec4(1.0);\n}\n")),
        QStringLiteral("#include 找不到"));
}

void EffectChainTest::plan_cacheReusesProgram()
{
    const QByteArray effect =
        effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\"}"));
    const Files files = baseFiles(
        effect, materialDocument(QByteArrayLiteral("{\"shader\":\"demo\",\"textures\":[\"1\"]}")),
        texturedFragment());
    WeProgramCache cache;

    QString error;
    const std::optional<EffectPlan> first =
        planEffect(makeEffect(), readerFor(files), &cache, &error);
    QVERIFY2(first.has_value(), qPrintable(error));
    // 缓存键带上 effect 目录：同名着色器在不同 effect 目录下可能是不同源码
    const QString key = programCacheKey(QStringLiteral("effects/demo/demo"),
                                        QHash<QString, qint32>{{QStringLiteral("HAS_TEXTURE"), 1}});
    QCOMPARE(cache.programs.size(), 1);
    QVERIFY(cache.programs.contains(key));
    QVERIFY(cache.failures.isEmpty());

    // 把缓存里的程序改个标记：第二次规划若仍取缓存，标记会出现在结果里
    cache.programs[key].program.cacheKey = QStringLiteral("cached-sentinel");
    const std::optional<EffectPlan> second =
        planEffect(makeEffect(), readerFor(files), &cache, &error);
    QVERIFY2(second.has_value(), qPrintable(error));
    QCOMPARE(second->passes.at(0).program.program.cacheKey, QStringLiteral("cached-sentinel"));
}

void EffectChainTest::plan_cacheReusesFailure()
{
    const QByteArray effect =
        effectDocument(QByteArrayLiteral("{\"material\":\"materials/demo.json\"}"));
    const QByteArray material = materialDocument(QByteArrayLiteral("{\"shader\":\"demo\"}"));
    Files files = baseFiles(effect, material,
                            QByteArrayLiteral("uniform mat2 g_Bad;\nvoid main()\n{\n    "
                                              "gl_FragColor = vec4(1.0);\n}\n"));
    WeProgramCache cache;

    QString error;
    QVERIFY2(!planEffect(makeEffect(), readerFor(files), &cache, &error).has_value(), "本应失败");
    QVERIFY2(error.contains("不支持的 uniform 类型"), qPrintable(error));
    QCOMPARE(cache.failures.size(), 1);

    // 着色器改好后，同一缓存的键没变，仍然走缓存里的失败
    files.insert(QStringLiteral("shaders/demo.frag"),
                 QByteArrayLiteral("void main()\n{\n    gl_FragColor = vec4(1.0);\n}\n"));
    error.clear();
    QVERIFY2(!planEffect(makeEffect(), readerFor(files), &cache, &error).has_value(),
             "本应复用缓存的失败");
    QVERIFY2(error.contains("不支持的 uniform 类型"), qPrintable(error));

    // 换一个空缓存就能正常规划
    WeProgramCache fresh;
    const std::optional<EffectPlan> plan =
        planEffect(makeEffect(), readerFor(files), &fresh, &error);
    QVERIFY2(plan.has_value(), qPrintable(error));
    QVERIFY(fresh.programs.size() == 1);
    QVERIFY(fresh.failures.isEmpty());
}

void EffectChainTest::plan_usesTime()
{
    const QByteArray effect =
        effectDocument(QByteArrayLiteral("{\"material\":\"materials/plain.json\"},"
                                         "{\"material\":\"materials/timed.json\"}"));
    const Files files{
        {QStringLiteral("effects/demo/effect.json"), effect},
        {QStringLiteral("materials/plain.json"),
         materialDocument(QByteArrayLiteral("{\"shader\":\"demo\"}"))},
        {QStringLiteral("materials/timed.json"),
         materialDocument(QByteArrayLiteral("{\"shader\":\"timed\"}"))},
        {QStringLiteral("shaders/demo.vert"), plainVertex()},
        {QStringLiteral("shaders/demo.frag"),
         QByteArrayLiteral("void main()\n{\n    gl_FragColor = vec4(1.0);\n}\n")},
        {QStringLiteral("shaders/timed.vert"), plainVertex()},
        {QStringLiteral("shaders/timed.frag"), timedFragment()},
    };

    QString error;
    const std::optional<EffectPlan> plan =
        planEffect(makeEffect(), readerFor(files), nullptr, &error);
    QVERIFY2(plan.has_value(), qPrintable(error));
    QCOMPARE(plan->passes.size(), 2);
    QVERIFY(!plan->passes.at(0).program.usesTime);
    QVERIFY(plan->passes.at(1).program.usesTime);
    // 任意一个 pass 引用 g_Time，整个 effect 就算动态
    QVERIFY(plan->usesTime);
}

QTEST_GUILESS_MAIN(EffectChainTest)

#include "tst_effectchain.moc"
