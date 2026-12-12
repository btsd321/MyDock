/**
 * @file   MdlTestBytes.hpp
 * @brief  合成 WE puppet 模型（`.mdl`）字节的测试夹具：MdlSpec 描述可调项，makeMdlBytes() 拼字节。
 *
 * @details
 * 布局按本机创意工坊样本实测确认：MDLV v23（80 字节顶点步长、四骨骼蒙皮）、MDLS v4（骨骼记录 +
 * 未知尾部）、MDLA v6（每骨 36 字节关键帧，键数 = 帧数 + 1）。默认值给出一个能解析通过的最小模型，
 * 各 `bad*` 字段用于注入损坏结构，验证解析器的拒绝路径。
 */
#pragma once

#include <QByteArray>
#include <QtGlobal>
#include <array>

#include "ByteWriter.hpp"

namespace my_dock::wallpaper::format::testing
{
/// MDLV 头里的网格标志位（本机样本取值）。
inline constexpr quint32 kMdlMeshFlags = 0x01800009U;

/// MDLV 头里的顶点标志位：位置 + 法线 + 切线 + 贴图坐标 + 四骨骼蒙皮（步长 80）。
inline constexpr quint32 kMdlVertexFlags = 0x0180000FU;

/**
 * @brief 合成模型的可调项；默认值是「一个能解析通过的最小模型」。
 */
struct MdlSpec
{
    qint32 mdlvVersion{23};                ///< MDLV 版本
    qint32 mdlsVersion{4};                 ///< MDLS 版本
    qint32 mdlaVersion{6};                 ///< MDLA 版本
    qint32 boneCount{1};                   ///< 骨骼数
    qint32 frames{2};                      ///< 动画帧数
    QByteArray mode{"loop"};               ///< 播放模式字符串
    float fps{30.0F};                      ///< 帧率
    bool includeAnimation{true};           ///< 是否写 MDLA 段
    qint32 animationCount{1};              ///< MDLA 头部声明的动画数
    qint32 trackKeyCount{-1};              ///< 每轨关键帧数；<0 表示 frames + 1
    quint32 boneMatrixBytes{64};           ///< 骨骼矩阵字节数（用于注入非法值）
    bool badParent{false};                 ///< 第一根骨骼的父级指向自己（乱序）
    quint16 badIndex{0};                   ///< 非 0 时第一个三角形的第三个下标改成它
    quint32 vertexFlags{kMdlVertexFlags};  ///< 顶点标志位（用于注入非法组合）
    qint32 badBoneIndex{-1};               ///< >= 0 时第一个顶点的四根骨骼下标都改成它
    bool badEndOffset{false};              ///< 结束偏移少指 4 字节（不落在 MDLA 上）
    bool quadMesh{false};                  ///< true 时生成覆盖图层尺寸的矩形网格（4 顶点 2 三角形）
    float meshWidth{8.0F};                 ///< 矩形网格宽（像素）
    float meshHeight{4.0F};                ///< 矩形网格高（像素）
    float boneX{4.0F};                     ///< 骨骼 rest 平移 x（像素）
    float boneY{6.0F};                     ///< 骨骼 rest 平移 y（像素）
    float keyXStep{1.0F};                  ///< 第 n 个关键帧的 x = n * keyXStep
    float keyY{1.0F};                      ///< 关键帧的 y
    float keyAngleStep{0.5F};              ///< 第 n 个关键帧的旋转 = n * keyAngleStep（弧度）
    float keyScaleY{2.0F};                 ///< 关键帧的 y 缩放
    std::array<float, 4> keyXStepByBone{1.0F, 1.0F, 1.0F, 1.0F};  ///< 每根骨骼的关键帧 x 步长
    std::array<quint32, 4> vertexBones{0U, 0U, 0U, 0U};           ///< 顶点的四根骨骼下标
    std::array<float, 4> vertexWeights{1.0F, 0.0F, 0.0F, 0.0F};   ///< 顶点的四骨权重
};

/**
 * @brief 拼一个 80 字节顶点（位置 + 法线 + 切线 + 四骨骼索引与权重 + uv）。
 * @param x 位置 x（像素）。
 * @param y 位置 y（像素）。
 * @param u 贴图 u。
 * @param v 贴图 v。
 * @param boneId 四根骨骼下标的取值（默认 0）。
 * @return 顶点字节。
 */
inline QByteArray makeMdlVertex(float x, float y, float u, float v, qint32 boneId = 0,
                                const std::array<quint32, 4>& bones = {0U, 0U, 0U, 0U},
                                const std::array<float, 4>& weights = {1.0F, 0.0F, 0.0F, 0.0F})
{
    ByteWriter writer;
    writer.f32(x).f32(y).f32(0.0F);                  // 位置
    writer.f32(0.0F).f32(0.0F).f32(1.0F);            // 法线
    writer.f32(1.0F).f32(0.0F).f32(0.0F).f32(1.0F);  // 切线
    // boneId 非 0 时四根骨骼都用它（旧用例的简写），否则按 bones 逐个写
    for (qint32 slot = 0; slot < 4; ++slot)
    {
        const quint32 value =
            boneId != 0 ? static_cast<quint32>(boneId) : bones[static_cast<size_t>(slot)];
        writer.u32(value);
    }
    for (const float weight : weights)
    {
        writer.f32(weight);
    }
    writer.f32(u).f32(v);  // 贴图坐标
    return writer.bytes();
}

/**
 * @brief 拼一个关键帧（位置 3 + 旋转 3 + 缩放 3）。
 * @param x 位置 x。
 * @param y 位置 y。
 * @param angle 旋转（弧度，取第 3 个分量）。
 * @param scaleX 缩放 x。
 * @param scaleY 缩放 y。
 * @return 关键帧字节。
 */
inline QByteArray makeMdlKeyframe(float x, float y, float angle, float scaleX, float scaleY)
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
inline QByteArray makeMdlBytes(const MdlSpec& spec)
{
    // MDLV：标志位、两张图像、材质路径、28 字节未知区、顶点标志位、顶点、索引、26 字节未知尾部
    ByteWriter mesh;
    mesh.cString("MDLV" + QByteArray::number(spec.mdlvVersion).rightJustified(4, '0'));
    mesh.u32(kMdlMeshFlags).u32(1).u32(1);
    mesh.cString(QByteArrayLiteral("materials/x.json"));
    mesh.raw(QByteArray(28, '\0'));
    mesh.u32(spec.vertexFlags);
    const qint32 bone = spec.badBoneIndex >= 0 ? spec.badBoneIndex : 0;
    if (spec.quadMesh)
    {
        // 矩形网格：位置以图片中心为原点、y 向上，uv 左上角为 0,0，正好覆盖整个图层
        const float halfWidth = spec.meshWidth / 2.0F;
        const float halfHeight = spec.meshHeight / 2.0F;
        mesh.u32(4U * 80U);
        mesh.raw(makeMdlVertex(-halfWidth, halfHeight, 0.0F, 0.0F, bone, spec.vertexBones,
                               spec.vertexWeights));
        mesh.raw(makeMdlVertex(halfWidth, halfHeight, 1.0F, 0.0F, bone, spec.vertexBones,
                               spec.vertexWeights));
        mesh.raw(makeMdlVertex(-halfWidth, -halfHeight, 0.0F, 1.0F, bone, spec.vertexBones,
                               spec.vertexWeights));
        mesh.raw(makeMdlVertex(halfWidth, -halfHeight, 1.0F, 1.0F, bone, spec.vertexBones,
                               spec.vertexWeights));
        mesh.u32(12U);
        mesh.u16(0).u16(1).u16(2);
        mesh.u16(1).u16(3).u16(2);
    }
    else
    {
        mesh.u32(2U * 80U);
        mesh.raw(makeMdlVertex(0.0F, 0.0F, 0.0F, 1.0F, bone));
        mesh.raw(makeMdlVertex(10.0F, 20.0F, 1.0F, 0.0F));
        mesh.u32(6U);
        mesh.u16(0).u16(1).u16(spec.badIndex != 0 ? spec.badIndex : 0);
    }
    mesh.raw(QByteArrayLiteral("\x00\x01\x10\x00"));
    mesh.raw(QByteArray(14, '\0'));
    // 未知尾部里记录索引个数（与上面的三角形一致）
    mesh.u32(spec.quadMesh ? 6U : 3U);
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
            bones.f32(spec.boneX).f32(spec.boneY).f32(0.0F).f32(1.0F);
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
    animation.cString(QStringLiteral("动画").toUtf8());
    animation.cString(spec.mode);
    animation.f32(spec.fps);
    animation.u32(static_cast<quint32>(spec.frames));
    animation.u32(0);
    animation.u32(static_cast<quint32>(spec.boneCount));
    const qint32 keyCount = spec.trackKeyCount >= 0 ? spec.trackKeyCount : spec.frames + 1;
    for (qint32 trackBone = 0; trackBone < spec.boneCount; ++trackBone)
    {
        animation.u32(0);
        animation.u32(static_cast<quint32>(keyCount) * 36U);
        for (qint32 key = 0; key < keyCount; ++key)
        {
            const float step =
                spec.keyXStepByBone[static_cast<size_t>(trackBone % 4)] * spec.keyXStep;
            animation.raw(makeMdlKeyframe(static_cast<float>(key) * step, spec.keyY,
                                          static_cast<float>(key) * spec.keyAngleStep, 1.0F,
                                          spec.keyScaleY));
        }
    }
    return file + animation.bytes();
}
}  // namespace my_dock::wallpaper::format::testing
