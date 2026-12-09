/**
 * @file   tst_materialdocument.cpp
 * @brief  模型 / 材质 / effect json 解析单测：字段映射、默认值、纹理槽占位、类型错误与失败路径。
 */
#include <QByteArray>
#include <QString>
#include <QTest>

#include "wallpaper/format/MaterialDocument.hpp"

using my_dock::wallpaper::format::EffectDocument;
using my_dock::wallpaper::format::MaterialDocument;
using my_dock::wallpaper::format::ModelDocument;
using my_dock::wallpaper::format::parseEffectDocument;
using my_dock::wallpaper::format::parseMaterialDocument;
using my_dock::wallpaper::format::parseModelDocument;

/**
 * @brief 材质类 json 解析用例。
 */
class MaterialDocumentTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 模型字段与默认值。
    void parseModel_readsFields();
    /// @brief 材质 pass：shader、混合、combo、常量、纹理槽占位。
    void parseMaterial_readsPasses();
    /// @brief 没有 pass、pass 全是坏元素、JSON 无效都失败。
    void parseMaterial_withoutPasses_fails();
    /// @brief effect：pass 材质、target、bind 与 fbo。
    void parseEffect_readsPassesAndFbos();
    /// @brief effect 里类型错误的元素跳过，JSON 无效失败。
    void parseEffect_wrongTypes_skipped();
    /// @brief WE 手写 json 的注释与尾随逗号可以解析，字符串内容不受影响。
    void parseEffect_commentsAndTrailingCommas_accepted();
};

void MaterialDocumentTest::parseModel_readsFields()
{
    QString error;
    const auto model = parseModelDocument(
        R"({"material": "materials/1.json", "fullscreen": true, "passthrough": "true",
            "width": 1920, "height": "1080", "autosize": true,
            "puppet": "models/1_puppet.mdl"})",
        &error);
    QVERIFY2(model.has_value(), qPrintable(error));
    QCOMPARE(model->material, QStringLiteral("materials/1.json"));
    QVERIFY(model->fullscreen);
    QVERIFY(model->passthrough);
    QCOMPARE(model->width, 1920);
    QCOMPARE(model->height, 1080);
    QCOMPARE(model->puppet, QStringLiteral("models/1_puppet.mdl"));

    const auto defaults =
        parseModelDocument(R"({"width": -5, "material": 3, "puppet": false})", nullptr);
    QVERIFY(defaults.has_value());
    QVERIFY(defaults->material.isEmpty());
    QVERIFY(defaults->puppet.isEmpty());
    QVERIFY(!defaults->fullscreen);
    QCOMPARE(defaults->width, 0);

    QVERIFY(!parseModelDocument("not json", &error).has_value());
    QVERIFY(!parseModelDocument("[1]", nullptr).has_value());
}

void MaterialDocumentTest::parseMaterial_readsPasses()
{
    QString error;
    const auto material = parseMaterialDocument(R"({
        "passes": [
            {"shader": "genericimage4", "blending": "normal", "cullmode": "back",
             "depthtest": "enabled", "depthwrite": "enabled",
             "textures": ["1", null, 7, "masks/m"],
             "combos": {"TRANSPARENCY": 5, "BLEND": "2", "BAD": "x", "OBJ": {}},
             "constantshadervalues": {"speed": 1.0, "scale": "1.3 1.3"}},
            "skip-me",
            {"shader": "effects/shake"}
        ]
    })",
                                                &error);
    QVERIFY2(material.has_value(), qPrintable(error));
    QCOMPARE(material->passes.size(), 2);
    const auto& pass = material->passes.at(0);
    QCOMPARE(pass.shader, QStringLiteral("genericimage4"));
    QCOMPARE(pass.blending, QStringLiteral("normal"));
    QCOMPARE(pass.cullMode, QStringLiteral("back"));
    QCOMPARE(pass.depthTest, QStringLiteral("enabled"));
    QCOMPARE(pass.depthWrite, QStringLiteral("enabled"));
    // 下标即槽号：null 与类型不对的元素记空串占位
    QCOMPARE(pass.textures,
             QStringList({QStringLiteral("1"), QString(), QString(), QStringLiteral("masks/m")}));
    QCOMPARE(pass.combos.size(), 2);
    QCOMPARE(pass.combos.value(QStringLiteral("TRANSPARENCY")), 5);
    QCOMPARE(pass.combos.value(QStringLiteral("BLEND")), 2);
    QCOMPARE(pass.constants.value(QStringLiteral("scale")).toString(), QStringLiteral("1.3 1.3"));
    QCOMPARE(pass.constants.value(QStringLiteral("speed")).toDouble(), 1.0);

    // 缺省字段取默认值
    const auto& plain = material->passes.at(1);
    QCOMPARE(plain.blending, QStringLiteral("translucent"));
    QCOMPARE(plain.cullMode, QStringLiteral("nocull"));
    QCOMPARE(plain.depthTest, QStringLiteral("disabled"));
    QVERIFY(plain.textures.isEmpty());
    QVERIFY(plain.target.isEmpty());
}

void MaterialDocumentTest::parseMaterial_withoutPasses_fails()
{
    QString error;
    QVERIFY(!parseMaterialDocument("{}", &error).has_value());
    QVERIFY(!error.isEmpty());
    QVERIFY(!parseMaterialDocument(R"({"passes": []})", nullptr).has_value());
    QVERIFY(!parseMaterialDocument(R"({"passes": [1, "a", null]})", nullptr).has_value());
    QVERIFY(!parseMaterialDocument(R"({"passes": {"shader": "x"}})", nullptr).has_value());
    QVERIFY(!parseMaterialDocument("{\"passes\": [", nullptr).has_value());
}

void MaterialDocumentTest::parseEffect_readsPassesAndFbos()
{
    QString error;
    const auto effect = parseEffectDocument(R"({
        "name": "ui_editor_effect_blur_title",
        "passes": [
            {"material": "materials/effects/blur_downsample4.json",
             "target": "_rt_QuarterCompoBuffer1",
             "bind": [{"name": "previous", "index": 0}]},
            {"material": "materials/effects/blur_combine.json",
             "bind": [{"name": "_rt_QuarterCompoBuffer1", "index": 0},
                      {"name": "previous", "index": 2}]},
            {"command": "copy", "target": "_rt_copy"}
        ],
        "fbos": [
            {"name": "_rt_QuarterCompoBuffer1", "scale": 4, "format": "rgba_backbuffer"},
            {"name": "_rt_half"}
        ]
    })",
                                            &error);
    QVERIFY2(effect.has_value(), qPrintable(error));
    QCOMPARE(effect->name, QStringLiteral("ui_editor_effect_blur_title"));
    QCOMPARE(effect->passMaterials.size(), 3);
    QCOMPARE(effect->passOverrides.size(), 3);
    QCOMPARE(effect->passMaterials.at(0),
             QStringLiteral("materials/effects/blur_downsample4.json"));
    QVERIFY(effect->passMaterials.at(2).isEmpty());
    QCOMPARE(effect->passOverrides.at(0).target, QStringLiteral("_rt_QuarterCompoBuffer1"));
    QCOMPARE(effect->passOverrides.at(0).binds.value(0), QStringLiteral("previous"));
    QCOMPARE(effect->passOverrides.at(1).binds.size(), 2);
    QCOMPARE(effect->passOverrides.at(1).binds.value(2), QStringLiteral("previous"));
    QCOMPARE(effect->passOverrides.at(2).target, QStringLiteral("_rt_copy"));
    QCOMPARE(effect->fbos.size(), 2);
    QCOMPARE(effect->fbos.at(0).scale, 4);
    QCOMPARE(effect->fbos.at(0).format, QStringLiteral("rgba_backbuffer"));
    QCOMPARE(effect->fbos.at(1).scale, 1);
    QCOMPARE(effect->fbos.at(1).format, QStringLiteral("rgba8888"));
}

void MaterialDocumentTest::parseEffect_wrongTypes_skipped()
{
    const auto effect = parseEffectDocument(R"({
        "passes": [7, {"material": 3, "bind": [{"name": "a"}, {"index": 1}, "x",
                                                {"name": "b", "index": -1}]}],
        "fbos": [{"scale": 2}, {"name": "f", "scale": 0}, "bad"]
    })",
                                            nullptr);
    QVERIFY(effect.has_value());
    QVERIFY(effect->name.isEmpty());
    // 非对象元素占一个下标：passMaterials/passOverrides 与原数组一一对应，不做压缩
    QCOMPARE(effect->passMaterials.size(), 2);
    QVERIFY(effect->passMaterials.at(0).isEmpty());
    QVERIFY(effect->passMaterials.at(1).isEmpty());
    QVERIFY(effect->passOverrides.at(0).binds.isEmpty());
    QCOMPARE(effect->fbos.size(), 1);
    QCOMPARE(effect->fbos.at(0).scale, 1);

    // 没有 pass 的 effect 合法（只是什么也不做）
    const auto empty = parseEffectDocument("{}", nullptr);
    QVERIFY(empty.has_value());
    QVERIFY(empty->passMaterials.isEmpty());

    QString error;
    QVERIFY(!parseEffectDocument("{]", &error).has_value());
    QVERIFY(!error.isEmpty());
}

void MaterialDocumentTest::parseEffect_commentsAndTrailingCommas_accepted()
{
    QString error;
    const auto effect = parseEffectDocument(R"({
        // 行注释
        "name": "a // not comment, /* nor this */",
        /* 块注释
           跨行 */
        "passes": [
            {"material": "materials/x.json", "target": "_rt_A",},
        ],
        "fbos": [{"name": "_rt_A", "scale": 2,},],
    })",
                                            &error);
    QVERIFY2(effect.has_value(), qPrintable(error));
    QCOMPARE(effect->name, QStringLiteral("a // not comment, /* nor this */"));
    QCOMPARE(effect->passMaterials, QList<QString>{QStringLiteral("materials/x.json")});
    QCOMPARE(effect->passOverrides.at(0).target, QStringLiteral("_rt_A"));
    QCOMPARE(effect->fbos.size(), 1);
    QCOMPARE(effect->fbos.at(0).scale, 2);

    // 字符串里的转义引号不能让扫描器误判字符串边界
    const auto escaped = parseEffectDocument(R"({"name": "q\"//x", "passes": [],})", &error);
    QVERIFY2(escaped.has_value(), qPrintable(error));
    QCOMPARE(escaped->name, QStringLiteral("q\"//x"));

    // 未闭合的块注释吞掉剩余内容，结果不是有效 JSON
    QVERIFY(!parseEffectDocument("{\"name\": \"a\" /* open", nullptr).has_value());
}

QTEST_GUILESS_MAIN(MaterialDocumentTest)

#include "tst_materialdocument.moc"
