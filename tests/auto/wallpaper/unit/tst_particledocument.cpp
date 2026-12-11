/**
 * @file   tst_particledocument.cpp
 * @brief  ParticleDocument 单测：本机真实 preset、缺字段、越界与降级路径。
 *
 * @details
 * 夹具直接使用本机壁纸 3394688278 里 `particles/presets/leaves5.json` 的关键字段，
 * 其余用例注入缺 material、maxcount 非法、条目超限等损坏结构。
 */
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTest>
#include <optional>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/ParticleDocument.hpp"

using my_dock::wallpaper::format::kMaxTexImages;
using my_dock::wallpaper::format::parseSpriteSheetFrames;
using my_dock::wallpaper::format::parseSpriteSheetInfo;
using my_dock::wallpaper::format::SpriteSheetInfo;

using my_dock::wallpaper::format::kMaxParticleEmitters;
using my_dock::wallpaper::format::kMaxParticleItems;
using my_dock::wallpaper::format::kMaxParticles;
using my_dock::wallpaper::format::parseParticlePreset;
using my_dock::wallpaper::format::ParticlePreset;

namespace
{
/**
 * @brief 本机壁纸里 `leaves5` 的原文（关键字段，纹理与坐标保持原值）。
 * @return preset JSON 字节。
 */
QByteArray leaves5Json()
{
    return QByteArrayLiteral(R"({
        "animationmode": "randomframe",
        "children": [],
        "controlpoint": [{"flags": 0, "id": 0, "offset": "0 0 0"}],
        "emitter": [{"directions": "1 0.1 1", "distancemax": 750, "distancemin": 0,
                     "id": 10, "name": "sphererandom", "origin": "350 750 0", "rate": 20}],
        "flags": 4,
        "initializer": [
            {"id": 2, "max": 20, "min": 8, "name": "lifetimerandom"},
            {"exponent": 2, "id": 3, "max": 50, "min": 20, "name": "sizerandom"},
            {"id": 4, "max": "-50 -15 0", "min": "-100 -100 0", "name": "velocityrandom"},
            {"id": 5, "max": "255 192 248", "min": "255 255 255", "name": "colorrandom"},
            {"id": 7, "name": "turbulentvelocityrandom", "offset": 3, "scale": 0.5,
             "speedmax": 100, "speedmin": 35}
        ],
        "material": "materials/presets/leaves5.json",
        "maxcount": 20,
        "operator": [
            {"id": 11, "name": "movement"},
            {"fadeintime": 0.1, "fadeouttime": 0.9, "id": 12, "name": "alphafade"},
            {"id": 13, "name": "angularmovement"}
        ],
        "renderer": [{"id": 1, "name": "sprite"}],
        "sequencemultiplier": 3,
        "starttime": 3
    })");
}
}  // namespace

/**
 * @brief 粒子 preset 解析单测。
 */
class ParticleDocumentTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 真实 preset：发射器、初始化器、算子与渲染器按文档顺序解析出来。
    void parse_realPreset();

    /// @brief 缺 `material` 或缺省的 `maxcount` 非法时整份失败。
    void parse_rejectsMissingMaterialAndBadCount();

    /// @brief 条目数超限时整份失败，不截断。
    void parse_rejectsTooManyItems();

    /// @brief `.tex-json` 的雪碧图帧数：读出 frames、缺字段取 1、超大值钳到上限。
    void spriteFrames_readsAndClamps();

    /// @brief 没有 `renderer` 时按 `sprite`；`extra` 保留未建模字段。
    void parse_defaultsRendererAndKeepsExtra();
};

void ParticleDocumentTest::parse_realPreset()
{
    QString error;
    const std::optional<ParticlePreset> preset = parseParticlePreset(leaves5Json(), &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    QCOMPARE(preset->material, QStringLiteral("materials/presets/leaves5.json"));
    QCOMPARE(preset->animationMode, QStringLiteral("randomframe"));
    QCOMPARE(preset->maxCount, 20);
    QCOMPARE(preset->startTime, 3.0);
    QCOMPARE(preset->sequenceMultiplier, 3.0);
    QCOMPARE(preset->emitters.size(), qsizetype{1});
    QCOMPARE(preset->emitters.at(0).name, QStringLiteral("sphererandom"));
    QCOMPARE(preset->emitters.at(0).rate, 20.0);
    QCOMPARE(preset->emitters.at(0).origin, QVector3D(350.0F, 750.0F, 0.0F));
    QCOMPARE(preset->emitters.at(0).distanceMax, 750.0);
    QCOMPARE(preset->initializers.size(), qsizetype{5});
    QCOMPARE(preset->initializers.at(0).name, QStringLiteral("lifetimerandom"));
    QCOMPARE(preset->initializers.at(0).values.value(QStringLiteral("min")).toDouble(), 8.0);
    QCOMPARE(preset->initializers.at(4).name, QStringLiteral("turbulentvelocityrandom"));
    QCOMPARE(preset->initializers.at(4).values.value(QStringLiteral("scale")).toDouble(), 0.5);
    QCOMPARE(preset->operators.size(), qsizetype{3});
    QCOMPARE(preset->operators.at(1).name, QStringLiteral("alphafade"));
    QCOMPARE(preset->operators.at(1).values.value(QStringLiteral("fadeintime")).toDouble(), 0.1);
    QCOMPARE(preset->renderers, QStringList{QStringLiteral("sprite")});
}

void ParticleDocumentTest::parse_rejectsMissingMaterialAndBadCount()
{
    QString error;
    QVERIFY(!parseParticlePreset(QByteArrayLiteral(R"({"maxcount": 10})"), &error).has_value());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(!parseParticlePreset(QByteArrayLiteral(R"({"material": "m", "maxcount": 0})"), &error)
                 .has_value());
    QVERIFY(!error.isEmpty());

    error.clear();
    const QByteArray tooMany = QByteArrayLiteral("{\"material\": \"m\", \"maxcount\": ") +
                               QByteArray::number(kMaxParticles + 1) + QByteArrayLiteral("}");
    QVERIFY(!parseParticlePreset(tooMany, &error).has_value());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(!parseParticlePreset(QByteArrayLiteral("not json"), &error).has_value());
    QVERIFY(!error.isEmpty());
}

void ParticleDocumentTest::parse_rejectsTooManyItems()
{
    QString error;
    QByteArray emitters =
        QByteArrayLiteral("{\"material\": \"m\", \"maxcount\": 10, \"emitter\": [");
    for (qint32 index = 0; index < kMaxParticleEmitters + 1; ++index)
    {
        if (index > 0)
        {
            emitters += ',';
        }
        emitters += QByteArrayLiteral("{\"name\": \"sphererandom\"}");
    }
    emitters += QByteArrayLiteral("]}");
    QVERIFY(!parseParticlePreset(emitters, &error).has_value());
    QVERIFY(!error.isEmpty());

    error.clear();
    QByteArray operators =
        QByteArrayLiteral("{\"material\": \"m\", \"maxcount\": 10, \"operator\": [");
    for (qint32 index = 0; index < kMaxParticleItems + 1; ++index)
    {
        if (index > 0)
        {
            operators += ',';
        }
        operators += QByteArrayLiteral("{\"name\": \"movement\"}");
    }
    operators += QByteArrayLiteral("]}");
    QVERIFY(!parseParticlePreset(operators, &error).has_value());
    QVERIFY(!error.isEmpty());
}

void ParticleDocumentTest::spriteFrames_readsAndClamps()
{
    QCOMPARE(
        parseSpriteSheetFrames(QByteArrayLiteral(R"({"spritesheetsequences":[{"frames":5}]})")), 5);
    QCOMPARE(parseSpriteSheetFrames(QByteArrayLiteral(R"({"spritesheetsequences":[]})")), 1);
    QCOMPARE(parseSpriteSheetFrames(QByteArrayLiteral("{}")), 1);
    QCOMPARE(parseSpriteSheetFrames(QByteArrayLiteral("not json")), 1);
    const QByteArray huge = QByteArrayLiteral(R"({"spritesheetsequences":[{"frames":999999}]})");
    QCOMPARE(parseSpriteSheetFrames(huge), kMaxTexImages);
    QCOMPARE(
        parseSpriteSheetFrames(QByteArrayLiteral(R"({"spritesheetsequences":[{"frames":0}]})")), 1);

    // WE 的 width/height 是单帧尺寸：rosepetals 原文（5 帧、单帧 102.5x128，整图 512x128）
    const SpriteSheetInfo sheet = parseSpriteSheetInfo(
        QByteArrayLiteral(R"({"spritesheetsequences":[{"frames":5,"width":102.5,"height":128}]})"));
    QCOMPARE(sheet.frames, 5);
    QCOMPARE(sheet.frameSize, QSizeF(102.5, 128.0));
    QVERIFY(qAbs(sheet.frameRatio - 128.0 / 102.5) < 0.001);
    // leaves1 原文（30 帧、单帧 85.33x102.4，整图 512x512 排成 6 列 x 5 行）
    const SpriteSheetInfo grid = parseSpriteSheetInfo(QByteArrayLiteral(
        R"({"spritesheetsequences":[{"frames":30,"width":85.334,"height":102.4}]})"));
    QCOMPARE(grid.frames, 30);
    QVERIFY(qAbs(grid.frameRatio - 102.4 / 85.334) < 0.001);
    // 缺尺寸信息时按正方形，且帧尺寸为空（渲染侧按整张纹理一帧处理）
    const SpriteSheetInfo noSize =
        parseSpriteSheetInfo(QByteArrayLiteral(R"({"spritesheetsequences":[{"frames":5}]})"));
    QCOMPARE(noSize.frames, 5);
    QVERIFY(noSize.frameSize.isEmpty());
    QCOMPARE(noSize.frameRatio, 1.0);
    // 单帧方图：高/宽 = 1
    const SpriteSheetInfo single = parseSpriteSheetInfo(
        QByteArrayLiteral(R"({"spritesheetsequences":[{"frames":1,"width":256,"height":256}]})"));
    QCOMPARE(single.frames, 1);
    QCOMPARE(single.frameRatio, 1.0);
}

void ParticleDocumentTest::parse_defaultsRendererAndKeepsExtra()
{
    QString error;
    const std::optional<ParticlePreset> preset =
        parseParticlePreset(QByteArrayLiteral(R"({"material": "m", "maxcount": 3, "flags": 4,
                                "children": [1, 2], "controlpoint": []})"),
                            &error);
    QVERIFY2(preset.has_value(), qPrintable(error));
    QCOMPARE(preset->renderers, QStringList{QStringLiteral("sprite")});
    QVERIFY(preset->extra.contains(QStringLiteral("flags")));
    QVERIFY(preset->extra.contains(QStringLiteral("children")));
    QVERIFY(preset->extra.contains(QStringLiteral("controlpoint")));
    QVERIFY(!preset->extra.contains(QStringLiteral("maxcount")));
    QVERIFY(preset->emitters.isEmpty());
    QVERIFY(preset->initializers.isEmpty());
    QVERIFY(preset->operators.isEmpty());
}

QTEST_GUILESS_MAIN(ParticleDocumentTest)

#include "tst_particledocument.moc"
