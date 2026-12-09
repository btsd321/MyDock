/**
 * @file   tst_mdlfile.cpp
 * @brief  MdlFile 单测：用合成字节验证 puppet 模型（MDLV / MDLS / MDLA）的解析与拒绝路径。
 *
 * @details
 * 用例里的模型按本机创意工坊样本实测确认的布局拼出：MDLV v23（80 字节顶点步长）、
 * MDLS v4（骨骼记录 + 未知尾部）、MDLA v6（每骨 36 字节关键帧、键数 = 帧数 + 1）。
 * 拒绝路径覆盖版本、长度、索引越界、父级乱序、矩阵长度、播放模式与轨道长度。
 */
#include <QObject>
#include <QTest>
#include <array>
#include <memory>
#include <optional>

#include "FormatTestBytes.hpp"
#include "wallpaper/format/MdlFile.hpp"
#include "wallpaper/format/PkgArchive.hpp"

using my_dock::wallpaper::format::MdlAnimationMode;
using my_dock::wallpaper::format::MdlFile;
using my_dock::wallpaper::format::parseMdlFile;
using my_dock::wallpaper::format::testing::ByteWriter;

namespace
{
/// MDLV 头里的网格标志位（本机样本取值）。
constexpr quint32 kMeshFlags = 0x01800009U;

/// MDLV 头里的顶点标志位：位置 + 法线 + 切线 + 贴图坐标 + 四骨骼蒙皮（步长 80）。
constexpr quint32 kVertexFlags = 0x0180000FU;

/// 合成模型的可调项；默认值是「一个能解析通过的最小模型」。
struct ModelSpec
{
    qint32 mdlvVersion{23};                       ///< MDLV 版本
    qint32 mdlsVersion{4};                        ///< MDLS 版本
    qint32 mdlaVersion{6};                        ///< MDLA 版本
    qint32 boneCount{1};                          ///< 骨骼数
    qint32 frames{2};                             ///< 动画帧数
    QByteArray mode{"loop"};                      ///< 播放模式字符串
    float fps{30.0F};                             ///< 帧率
    bool includeAnimation{true};                  ///< 是否写 MDLA 段
    qint32 animationCount{1};                     ///< MDLA 头部声明的动画数
    qint32 trackKeyCount{-1};                     ///< 每轨关键帧数；<0 表示 frames + 1
    quint32 boneMatrixBytes{64};                  ///< 骨骼矩阵字节数（用于注入非法值）
    bool badParent{false};                        ///< 第一根骨骼的父级指向自己（乱序）
    quint16 badIndex{0};                          ///< 非 0 时第一个三角形的第三个下标改成它
    quint32 vertexFlags{kVertexFlags};            ///< 顶点标志位（用于注入非法组合）
    qint32 badBoneIndex{-1};                      ///< >= 0 时第一个顶点的四根骨骼下标都改成它
    bool badEndOffset{false};                     ///< 结束偏移少指 4 字节（不落在 MDLA 上）
};

/**
 * @brief 拼一个 80 字节顶点（位置 + 法线 + 切线 + 四骨骼索引与权重 + uv）。
 */
QByteArray makeVertex(float x, float y, float u, float v, qint32 boneId = 0)
{
    ByteWriter writer;
    writer.f32(x).f32(y).f32(0.0F);                  // 位置
    writer.f32(0.0F).f32(0.0F).f32(1.0F);            // 法线
    writer.f32(1.0F).f32(0.0F).f32(0.0F).f32(1.0F);  // 切线
    const quint32 bone = static_cast<quint32>(boneId);
    writer.u32(bone).u32(bone).u32(bone).u32(bone);  // 骨骼下标
    writer.f32(1.0F).f32(0.0F).f32(0.0F).f32(0.0F);  // 权重
    writer.f32(u).f32(v);                            // 贴图坐标
    return writer.bytes();
}

/**
 * @brief 拼一个关键帧（位置 3 + 旋转 3 + 缩放 3）。
 */
QByteArray makeKeyframe(float x, float y, float angle, float scaleX, float scaleY)
{
    ByteWriter writer;
    writer.f32(x).f32(y).f32(0.0F);
    writer.f32(0.0F).f32(0.0F).f32(angle);
    writer.f32(scaleX).f32(scaleY).f32(1.0F);
    return writer.bytes();
}

/**
 * @brief 按 spec 拼出一个完整的 `.mdl` 字节流。
 * @param spec 可调项。
 * @return 文件字节。
 */
QByteArray makeModel(const ModelSpec& spec)
{
    // MDLV：标志位、两张图像、材质路径、28 字节未知区、顶点标志位、顶点、索引、26 字节未知尾部
    ByteWriter mesh;
    mesh.cString("MDLV" + QByteArray::number(spec.mdlvVersion).rightJustified(4, '0'));
    mesh.u32(kMeshFlags).u32(1).u32(1);
    mesh.cString(QByteArrayLiteral("materials/x.json"));
    mesh.raw(QByteArray(28, '\0'));
    mesh.u32(spec.vertexFlags);
    mesh.u32(2U * 80U);
    mesh.raw(makeVertex(0.0F, 0.0F, 0.0F, 1.0F, spec.badBoneIndex >= 0 ? spec.badBoneIndex : 0));
    mesh.raw(makeVertex(10.0F, 20.0F, 1.0F, 0.0F));
    mesh.u32(6U);
    mesh.u16(0).u16(1).u16(spec.badIndex != 0 ? spec.badIndex : 0);
    mesh.raw(QByteArrayLiteral("\x00\x01\x10\x00"));
    mesh.raw(QByteArray(14, '\0'));
    mesh.u32(3U);  // 索引个数（与上面的三角形一致）
    mesh.raw(QByteArray(4, '\0'));

    // MDLS：结束偏移（稍后回填）、骨骼数、骨骼记录、未知尾部
    ByteWriter bones;
    for (qint32 index = 0; index < spec.boneCount; ++index)
    {
        bones.cString("bone" + QByteArray::number(index));
        bones.u32(0);
        if (index == 0)
        {
            bones.u32(spec.badParent ? 0U : 0xFFFFFFFFU);
        }
        else
        {
            bones.u32(static_cast<quint32>(index - 1));
        }
        bones.u32(spec.boneMatrixBytes);
        if (spec.boneMatrixBytes >= 64)
        {
            // 行主序 4×4：单位旋转 + 平移（与样本一致）
            bones.f32(1.0F).f32(0.0F).f32(0.0F).f32(0.0F);
            bones.f32(0.0F).f32(1.0F).f32(0.0F).f32(0.0F);
            bones.f32(0.0F).f32(0.0F).f32(1.0F).f32(0.0F);
            bones.f32(4.0F).f32(6.0F).f32(0.0F).f32(1.0F);
        }
        bones.cString(QByteArray());
    }
    const QByteArray bonesBytes = bones.bytes();
    // 结束偏移指向 MDLS 之后（未知尾部之后）的 MDLA 起始，与真实文件一致
    const qsizetype mdlaOffset = mesh.bytes().size() + 9 + 4 + 4 + bonesBytes.size() + 16;

    ByteWriter skeleton;
    skeleton.cString("MDLS" + QByteArray::number(spec.mdlsVersion).rightJustified(4, '0'));
    skeleton.u32(static_cast<quint32>(spec.badEndOffset ? mdlaOffset - 4 : mdlaOffset));
    skeleton.u32(static_cast<quint32>(spec.boneCount));
    skeleton.raw(bonesBytes);
    skeleton.raw(QByteArray(16, '\0'));  // 骨骼记录之后的未知字段

    QByteArray file = mesh.bytes() + skeleton.bytes();
    if (!spec.includeAnimation)
    {
        return file;
    }

    // MDLA：头部、动画头、每骨轨道
    ByteWriter animation;
    animation.cString("MDLA" + QByteArray::number(spec.mdlaVersion).rightJustified(4, '0'));
    animation.u32(0);
    animation.u32(static_cast<quint32>(spec.animationCount));
    animation.u32(7);  // 动画 id
    animation.u32(0);
    animation.cString("动画");
    animation.cString(spec.mode);
    animation.f32(spec.fps);
    animation.u32(static_cast<quint32>(spec.frames));
    animation.u32(0);
    animation.u32(static_cast<quint32>(spec.boneCount));
    const qint32 keyCount = spec.trackKeyCount >= 0 ? spec.trackKeyCount : spec.frames + 1;
    for (qint32 bone = 0; bone < spec.boneCount; ++bone)
    {
        animation.u32(0);
        animation.u32(static_cast<quint32>(keyCount) * 36U);
        for (qint32 key = 0; key < keyCount; ++key)
        {
            animation.raw(makeKeyframe(static_cast<float>(key), 1.0F, 0.5F * static_cast<float>(key),
                                       1.0F, 2.0F));
        }
    }
    return file + animation.bytes();
}
}  // namespace

/**
 * @brief MdlFile 解析单测。
 */
class MdlFileTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 最小模型：顶点、三角形、骨骼与动画都按原样解析出来。
    void parse_minimalModel();

    /// @brief 没有 MDLA 段时视为「只有网格与骨架」，不算失败。
    void parse_withoutAnimation();

    /// @brief 声明多条动画时只取第一条并标记截断。
    void parse_truncatesExtraAnimations();

    /// @brief 版本不支持时拒绝。
    void parse_rejectsUnsupportedVersion_data();
    void parse_rejectsUnsupportedVersion();

    /// @brief 结构损坏（索引越界、矩阵长度不对、父级乱序）时拒绝。
    void parse_rejectsBrokenStructure_data();
    void parse_rejectsBrokenStructure();

    /// @brief 动画头与轨道非法时拒绝。
    void parse_rejectsBrokenAnimation_data();
    void parse_rejectsBrokenAnimation();

    /// @brief 空文件与截断文件被拒绝且不崩溃。
    void parse_rejectsEmptyAndTruncated();

    /// @brief 真实样本：`MYDOCK_WE_SAMPLE_PKG` 里的每个 `*_puppet.mdl` 都解析通过且自洽。
    void parse_realSamples();
};

void MdlFileTest::parse_minimalModel()
{
    QString error;
    const std::optional<MdlFile> model = parseMdlFile(makeModel(ModelSpec{}), &error);
    QVERIFY2(model.has_value(), qPrintable(error));
    QCOMPARE(model->vertices.size(), qsizetype{2});
    QCOMPARE(model->vertices.at(1).position, QPointF(10.0, 20.0));
    QCOMPARE(model->vertices.at(1).uv, QPointF(1.0, 0.0));
    QCOMPARE(model->vertices.at(0).weights.at(0), qreal{1.0});
    QCOMPARE(model->triangles.size(), qsizetype{1});
    QCOMPARE(model->triangles.at(0).at(1), quint16{1});
    QCOMPARE(model->bones.size(), qsizetype{1});
    QCOMPARE(model->bones.at(0).parent, qint32{-1});
    QCOMPARE(model->bones.at(0).name, QStringLiteral("bone0"));
    // 文件里的矩阵按行主序存放、平移在最后一行；解析后转成 Qt 的列向量约定（平移在最后一列）
    QCOMPARE(model->bones.at(0).rest.column(3), QVector4D(4.0F, 6.0F, 0.0F, 1.0F));
    QCOMPARE(model->bones.at(0).rest.map(QVector3D(0.0F, 0.0F, 0.0F)), QVector3D(4.0F, 6.0F, 0.0F));
    QCOMPARE(model->animationCount, qint32{1});
    QVERIFY(!model->animationsTruncated);
    QCOMPARE(model->animations.size(), qsizetype{1});
    const auto& animation = model->animations.at(0);
    QCOMPARE(animation.id, qint32{7});
    QCOMPARE(animation.name, QStringLiteral("动画"));
    QCOMPARE(animation.fps, qreal{30.0});
    QCOMPARE(animation.frames, qint32{2});
    QCOMPARE(animation.mode, MdlAnimationMode::Loop);
    QCOMPARE(animation.tracks.size(), qsizetype{1});
    QCOMPARE(animation.tracks.at(0).size(), qsizetype{3});
    QCOMPARE(animation.tracks.at(0).at(2).angle, qreal{1.0});
    QCOMPARE(animation.tracks.at(0).at(2).scale, QPointF(1.0, 2.0));
}

void MdlFileTest::parse_withoutAnimation()
{
    ModelSpec spec;
    spec.includeAnimation = false;
    QString error;
    const std::optional<MdlFile> model = parseMdlFile(makeModel(spec), &error);
    QVERIFY2(model.has_value(), qPrintable(error));
    QVERIFY(model->animations.isEmpty());
    QCOMPARE(model->animationCount, qint32{0});
    QCOMPARE(model->bones.size(), qsizetype{1});
}

void MdlFileTest::parse_truncatesExtraAnimations()
{
    ModelSpec spec;
    spec.animationCount = 3;
    QString error;
    const std::optional<MdlFile> model = parseMdlFile(makeModel(spec), &error);
    QVERIFY2(model.has_value(), qPrintable(error));
    QCOMPARE(model->animationCount, qint32{3});
    QVERIFY(model->animationsTruncated);
    QCOMPARE(model->animations.size(), qsizetype{1});
}

void MdlFileTest::parse_rejectsUnsupportedVersion_data()
{
    QTest::addColumn<int>("which");
    QTest::addColumn<int>("version");
    QTest::newRow("MDLV 22") << 0 << 22;
    QTest::newRow("MDLV 24") << 0 << 24;
    QTest::newRow("MDLS 5") << 1 << 5;
    QTest::newRow("MDLA 7") << 2 << 7;
}

void MdlFileTest::parse_rejectsUnsupportedVersion()
{
    QFETCH(int, which);
    QFETCH(int, version);
    ModelSpec spec;
    if (which == 0)
    {
        spec.mdlvVersion = version;
    }
    else if (which == 1)
    {
        spec.mdlsVersion = version;
    }
    else
    {
        spec.mdlaVersion = version;
    }
    QString error;
    QVERIFY(!parseMdlFile(makeModel(spec), &error).has_value());
    QVERIFY(!error.isEmpty());
}

void MdlFileTest::parse_rejectsBrokenStructure_data()
{
    QTest::addColumn<int>("kind");
    QTest::newRow("三角形索引越界") << 0;
    QTest::newRow("骨骼矩阵长度") << 1;
    QTest::newRow("骨骼父级乱序") << 2;
    QTest::newRow("顶点引用越界骨骼") << 3;
    QTest::newRow("皮肤标志位只设一半") << 4;
    QTest::newRow("结束偏移不指向 MDLA") << 5;
}

void MdlFileTest::parse_rejectsBrokenStructure()
{
    QFETCH(int, kind);
    ModelSpec spec;
    if (kind == 0)
    {
        spec.badIndex = 0xFFFFU;
    }
    else if (kind == 1)
    {
        spec.boneMatrixBytes = 60;
    }
    else if (kind == 2)
    {
        spec.badParent = true;
    }
    else if (kind == 3)
    {
        spec.badBoneIndex = 5;
    }
    else if (kind == 4)
    {
        spec.vertexFlags = 0x00800009U;
    }
    else
    {
        spec.badEndOffset = true;
    }
    QString error;
    QVERIFY(!parseMdlFile(makeModel(spec), &error).has_value());
    QVERIFY(!error.isEmpty());
}

void MdlFileTest::parse_rejectsBrokenAnimation_data()
{
    QTest::addColumn<int>("kind");
    QTest::newRow("播放模式") << 0;
    QTest::newRow("轨道关键帧不足") << 1;
    QTest::newRow("轨道关键帧过多") << 3;
    QTest::newRow("帧率为 0") << 2;
}

void MdlFileTest::parse_rejectsBrokenAnimation()
{
    QFETCH(int, kind);
    ModelSpec spec;
    if (kind == 0)
    {
        spec.mode = QByteArrayLiteral("bounce");
    }
    else if (kind == 1)
    {
        spec.trackKeyCount = 1;  // 少于帧数 + 1
    }
    else if (kind == 3)
    {
        spec.trackKeyCount = 4;  // 多于帧数 + 1
    }
    else
    {
        spec.fps = 0.0F;
    }
    QString error;
    QVERIFY(!parseMdlFile(makeModel(spec), &error).has_value());
    QVERIFY(!error.isEmpty());
}

void MdlFileTest::parse_rejectsEmptyAndTruncated()
{
    QString error;
    QVERIFY(!parseMdlFile(QByteArray(), &error).has_value());
    QVERIFY(!error.isEmpty());

    const QByteArray model = makeModel(ModelSpec{});
    error.clear();
    QVERIFY(!parseMdlFile(model.left(model.size() / 2), &error).has_value());
    QVERIFY(!error.isEmpty());
    error.clear();
    QVERIFY(!parseMdlFile(model.left(20), &error).has_value());
    QVERIFY(!error.isEmpty());
}

void MdlFileTest::parse_realSamples()
{
    const QString pkgPath = qEnvironmentVariable("MYDOCK_WE_SAMPLE_PKG");
    if (pkgPath.isEmpty())
    {
        QSKIP("未设置 MYDOCK_WE_SAMPLE_PKG");
    }
    QString error;
    const std::unique_ptr<my_dock::wallpaper::format::PkgArchive> archive =
        my_dock::wallpaper::format::PkgArchive::open(pkgPath, &error);
    QVERIFY2(archive != nullptr, qPrintable(error));
    qint32 parsed = 0;
    for (const my_dock::wallpaper::format::PkgEntry& entry : archive->entries())
    {
        if (!entry.path.endsWith(QStringLiteral("_puppet.mdl"), Qt::CaseInsensitive))
        {
            continue;
        }
        const std::optional<QByteArray> bytes = archive->readEntry(entry, &error);
        QVERIFY2(bytes.has_value(), qPrintable(entry.path + QStringLiteral("：") + error));
        const std::optional<MdlFile> model = parseMdlFile(*bytes, &error);
        QVERIFY2(model.has_value(), qPrintable(entry.path + QStringLiteral("：") + error));
        QVERIFY(!model->vertices.isEmpty());
        QVERIFY(!model->triangles.isEmpty());
        QVERIFY(!model->bones.isEmpty());
        QVERIFY(!model->animations.isEmpty());
        // 蒙皮下标必须落在骨骼表内，否则渲染时会读到不存在的骨骼
        for (const auto& vertex : model->vertices)
        {
            for (const qint32 bone : vertex.bones)
            {
                QVERIFY2(bone >= 0 && bone < model->bones.size(),
                         qPrintable(QStringLiteral("%1：骨骼下标 %2 越界").arg(entry.path).arg(bone)));
            }
        }
        ++parsed;
    }
    QVERIFY2(parsed > 0, "样本包里没有 puppet 模型");
    qInfo().noquote() << "解析样本模型" << parsed << "个";
}

QTEST_GUILESS_MAIN(MdlFileTest)
#include "tst_mdlfile.moc"
