/**
 * @file   tst_scenedocument.cpp
 * @brief  parseSceneDocument 单测：相机、全局参数、对象类型、向量的多种写法、类型错误与上限。
 */
#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTest>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/SceneDocument.hpp"

using my_dock::wallpaper::format::kMaxJsonDocumentBytes;
using my_dock::wallpaper::format::kMaxSceneObjects;
using my_dock::wallpaper::format::parseSceneDocument;
using my_dock::wallpaper::format::SceneDocument;
using my_dock::wallpaper::format::SceneObjectKind;

namespace
{
/**
 * @brief 解析并要求成功。
 * @param json 文档文本。
 * @return 文档；失败时返回默认文档（调用方用 QVERIFY 检查 ok）。
 * @param ok 输出是否成功。
 */
SceneDocument parseOk(const QByteArray& json, bool* ok)
{
    QString error;
    const auto document = parseSceneDocument(json, &error);
    *ok = document.has_value();
    if (!*ok)
    {
        qWarning("%s", qPrintable(error));
        return SceneDocument{};
    }
    return *document;
}
}  // namespace

/**
 * @brief scene.json 解析用例。
 */
class SceneDocumentTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 典型文档：相机、清屏色、正交投影、bloom 与 extra。
    void parse_typicalScene_readsCameraAndGeneral();
    /// @brief 向量写法：空格字符串、数组、对象、单数字广播、用户属性包装。
    void parse_vectorForms_allAccepted();
    /// @brief 对象类型按键判定，效果链的 passes 按下标存放。
    void parse_objects_kindsAndEffects();

    /// @brief instanceoverride 的 6 个倍率按数字或 `{user,value}` 两种形态读取。
    void parse_particleInstanceOverride_readsFactors();
    /// @brief 字段类型错误取默认值，非对象元素跳过。
    void parse_wrongTypes_fallBackToDefaults();
    /// @brief 无效 JSON、根不是对象、超过大小与对象数上限都失败。
    void parse_invalidOrOversized_fails();
    /// @brief 缺省 camera / general 时取默认值，BOM 可接受。
    void parse_minimalDocument_usesDefaults();
};

void SceneDocumentTest::parse_typicalScene_readsCameraAndGeneral()
{
    const QByteArray json = R"({
        "camera": {"center": "0.00000 0.00000 -1.00000", "eye": "0 0 5", "up": "0 1 0"},
        "general": {
            "clearcolor": "0.70000 0.70000 0.70000",
            "clearenabled": false,
            "bloom": true,
            "orthogonalprojection": {"width": 4032, "height": 2304},
            "fov": 50.0
        },
        "objects": []
    })";
    bool ok = false;
    const SceneDocument document = parseOk(json, &ok);
    QVERIFY(ok);
    QCOMPARE(document.camera.center, QVector3D(0.0F, 0.0F, -1.0F));
    QCOMPARE(document.camera.eye, QVector3D(0.0F, 0.0F, 5.0F));
    QCOMPARE(document.general.clearColor, QColor(179, 179, 179));
    QVERIFY(!document.general.clearEnabled);
    QVERIFY(document.general.bloom);
    QCOMPARE(document.general.orthogonalSize, QSize(4032, 2304));
    QCOMPARE(document.general.extra.value(QStringLiteral("fov")).toDouble(), 50.0);
    QVERIFY(!document.general.extra.contains(QStringLiteral("clearcolor")));
}

void SceneDocumentTest::parse_vectorForms_allAccepted()
{
    const QByteArray json = R"({
        "objects": [
            {"image": "models/a.json", "origin": "1 2 3", "scale": [2, 3, 4],
             "angles": {"x": 10, "y": 20, "z": 30}, "size": "100.5 50"},
            {"image": "models/b.json", "origin": {"user": "pos", "value": "4\t5   6"},
             "scale": 2, "size": [7, 8], "color": "1 0 0.5"},
            {"image": "models/c.json", "origin": ["1", "2", "3"], "scale": "1.5",
             "alpha": "0.25", "visible": {"user": "show", "value": false}}
        ]
    })";
    bool ok = false;
    const SceneDocument document = parseOk(json, &ok);
    QVERIFY(ok);
    QCOMPARE(document.objects.size(), 3);
    const auto& first = document.objects.at(0);
    QCOMPARE(first.origin, QVector3D(1.0F, 2.0F, 3.0F));
    QCOMPARE(first.scale, QVector3D(2.0F, 3.0F, 4.0F));
    QCOMPARE(first.angles, QVector3D(10.0F, 20.0F, 30.0F));
    QCOMPARE(first.size, QVector2D(100.5F, 50.0F));
    const auto& second = document.objects.at(1);
    QCOMPARE(second.origin, QVector3D(4.0F, 5.0F, 6.0F));
    QCOMPARE(second.scale, QVector3D(2.0F, 2.0F, 2.0F));
    QCOMPARE(second.size, QVector2D(7.0F, 8.0F));
    QCOMPARE(second.color, QColor(255, 0, 128));
    const auto& third = document.objects.at(2);
    QCOMPARE(third.origin, QVector3D(1.0F, 2.0F, 3.0F));
    QCOMPARE(third.scale, QVector3D(1.5F, 1.5F, 1.5F));
    QCOMPARE(third.alpha, 0.25);
    QVERIFY(!third.visible);
}

void SceneDocumentTest::parse_objects_kindsAndEffects()
{
    const QByteArray json = R"({
        "objects": [
            {"id": 16, "name": "1", "image": "models/1.json", "parent": 3,
             "castshadow": false,
             "effects": [
                {"file": "effects/shake/effect.json", "id": 239, "visible": false,
                 "passes": [{"constantshadervalues": {"speed": 1.0},
                             "textures": [null, "masks/shake"]}]},
                {"id": 5},
                "not-an-object"
             ]},
            {"particle": "particles/leaves.json"},
            {"text": {"value": "hi"}},
            {"sound": ["a.mp3"]},
            {"light": "point"},
            {"model": "x"}
        ]
    })";
    bool ok = false;
    const SceneDocument document = parseOk(json, &ok);
    QVERIFY(ok);
    QCOMPARE(document.objects.size(), 6);
    const auto& particle = document.objects.at(1);
    QCOMPARE(particle.kind, SceneObjectKind::Particle);
    QCOMPARE(particle.particle, QStringLiteral("particles/leaves.json"));
    QVERIFY(!particle.extra.contains(QStringLiteral("particle")));
    const auto& image = document.objects.at(0);
    QCOMPARE(image.kind, SceneObjectKind::Image);
    QCOMPARE(image.id, 16);
    QCOMPARE(image.name, QStringLiteral("1"));
    QCOMPARE(image.image, QStringLiteral("models/1.json"));
    QCOMPARE(image.parent, 3);
    QVERIFY(image.extra.contains(QStringLiteral("castshadow")));
    QVERIFY(!image.extra.contains(QStringLiteral("effects")));
    // 没有 file 的效果与非对象元素跳过
    QCOMPARE(image.effects.size(), 1);
    const auto& effect = image.effects.at(0);
    QCOMPARE(effect.file, QStringLiteral("effects/shake/effect.json"));
    QCOMPARE(effect.id, 239);
    QVERIFY(!effect.visible);
    const QJsonObject pass0 = effect.passes.value(QStringLiteral("0")).toObject();
    QCOMPARE(pass0.value(QStringLiteral("textures")).toArray().at(1).toString(),
             QStringLiteral("masks/shake"));

    QCOMPARE(document.objects.at(1).kind, SceneObjectKind::Particle);
    QCOMPARE(document.objects.at(2).kind, SceneObjectKind::Text);
    QCOMPARE(document.objects.at(3).kind, SceneObjectKind::Sound);
    QCOMPARE(document.objects.at(4).kind, SceneObjectKind::Light);
    QCOMPARE(document.objects.at(5).kind, SceneObjectKind::Unknown);
    QCOMPARE(document.objects.at(5).parent, -1);
}

void SceneDocumentTest::parse_particleInstanceOverride_readsFactors()
{
    const QByteArray json = R"({
        "objects": [
            {"id": 24, "particle": "particles/leaves5.json",
             "instanceoverride": {"alpha": 0.82, "count": 2.0, "lifetime": 2.0,
                                  "rate": 2.68, "size": 5.0, "speed": 1.12}},
            {"id": 25, "particle": "p.json",
             "instanceoverride": {"size": {"user": "size", "value": 3.0}}},
            {"id": 26, "image": "models/1.json",
             "instanceoverride": {"alpha": 2.0, "count": -3}},
            {"id": 27, "particle": "p.json", "instanceoverride": "not-an-object"}
        ]
    })";
    bool ok = false;
    const SceneDocument document = parseOk(json, &ok);
    QVERIFY(ok);
    QCOMPARE(document.objects.size(), 4);
    const auto& overridden = document.objects.at(0);
    QCOMPARE(overridden.particleInstance.alpha, 0.82);
    QCOMPARE(overridden.particleInstance.count, 2.0);
    QCOMPARE(overridden.particleInstance.lifetime, 2.0);
    QCOMPARE(overridden.particleInstance.rate, 2.68);
    QCOMPARE(overridden.particleInstance.size, 5.0);
    QCOMPARE(overridden.particleInstance.speed, 1.12);
    QVERIFY(!overridden.extra.contains(QStringLiteral("instanceoverride")));
    // `{user,value}` 形态同样读得到；其余键没写就保持 1.0
    QCOMPARE(document.objects.at(1).particleInstance.size, 3.0);
    QCOMPARE(document.objects.at(1).particleInstance.count, 1.0);
    // 负倍率按 0、alpha 封顶到 1.0
    QCOMPARE(document.objects.at(2).particleInstance.alpha, 1.0);
    QCOMPARE(document.objects.at(2).particleInstance.count, 0.0);
    // 不是对象时整块取默认值
    QCOMPARE(document.objects.at(3).particleInstance.size, 1.0);
    QCOMPARE(document.objects.at(3).particleInstance.alpha, 1.0);
}

void SceneDocumentTest::parse_wrongTypes_fallBackToDefaults()
{
    const QByteArray json = R"({
        "camera": "broken",
        "general": {"clearcolor": "red", "orthogonalprojection": null, "bloom": "maybe"},
        "objects": [
            42, null,
            {"image": 7, "origin": "1 x 3", "scale": [], "size": {"w": 3},
             "alpha": 5, "id": "abc", "visible": [], "color": "1 1"}
        ]
    })";
    bool ok = false;
    const SceneDocument document = parseOk(json, &ok);
    QVERIFY(ok);
    QCOMPARE(document.camera.up, QVector3D(0.0F, 1.0F, 0.0F));
    QCOMPARE(document.general.clearColor, QColor(179, 179, 179));
    QVERIFY(document.general.orthogonalSize.isEmpty());
    QVERIFY(!document.general.bloom);
    QCOMPARE(document.objects.size(), 1);
    const auto& object = document.objects.at(0);
    QCOMPARE(object.kind, SceneObjectKind::Image);
    QVERIFY(object.image.isEmpty());
    QCOMPARE(object.origin, QVector3D());
    QCOMPARE(object.scale, QVector3D(1.0F, 1.0F, 1.0F));
    QCOMPARE(object.size, QVector2D());
    QCOMPARE(object.alpha, 1.0);
    QCOMPARE(object.id, 0);
    QVERIFY(object.visible);
    QCOMPARE(object.color, QColor(Qt::white));
}

void SceneDocumentTest::parse_invalidOrOversized_fails()
{
    QString error;
    QVERIFY(!parseSceneDocument("{not json", &error).has_value());
    QVERIFY(!error.isEmpty());
    QVERIFY(!parseSceneDocument("[]", nullptr).has_value());
    QVERIFY(!parseSceneDocument(QByteArray(), nullptr).has_value());

    QByteArray huge = "{\"pad\":\"";
    huge.append(QByteArray(static_cast<qsizetype>(kMaxJsonDocumentBytes), 'x'));
    huge.append("\"}");
    error.clear();
    QVERIFY(!parseSceneDocument(huge, &error).has_value());
    QVERIFY(!error.isEmpty());

    QJsonArray objects;
    for (qint32 index = 0; index <= kMaxSceneObjects; ++index)
    {
        objects.append(QJsonObject{{QStringLiteral("id"), index}});
    }
    const QByteArray tooMany =
        QJsonDocument(QJsonObject{{QStringLiteral("objects"), objects}}).toJson();
    QVERIFY(!parseSceneDocument(tooMany, nullptr).has_value());

    // 恰好在上限内可以解析
    objects.removeLast();
    const QByteArray atLimit =
        QJsonDocument(QJsonObject{{QStringLiteral("objects"), objects}}).toJson();
    const auto document = parseSceneDocument(atLimit, nullptr);
    QVERIFY(document.has_value());
    QCOMPARE(document->objects.size(), kMaxSceneObjects);
}

void SceneDocumentTest::parse_minimalDocument_usesDefaults()
{
    bool ok = false;
    const SceneDocument document = parseOk("\xEF\xBB\xBF{}", &ok);
    QVERIFY(ok);
    QCOMPARE(document.camera.center, QVector3D(0.0F, 0.0F, -1.0F));
    QVERIFY(document.general.clearEnabled);
    QVERIFY(document.objects.isEmpty());
}

QTEST_GUILESS_MAIN(SceneDocumentTest)

#include "tst_scenedocument.moc"
