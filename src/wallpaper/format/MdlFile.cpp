/**
 * @file   MdlFile.cpp
 * @brief  puppet 模型解析实现（布局与取值口径见头文件）。
 *
 * @details
 * 解析顺序与文件一致：MDLV 网格 → MDLS 骨架 → MDLA 动画。三处「未公开字段」的处理方式：
 * - MDLV：顶点标志位与材质路径之后有 28 字节未知区（本机样本全 0），读第二个标志位前跳过；
 * - MDLV 索引之后到 MDLS 之间有 26 字节未知区（本机样本内容固定但字段含义未知），
 *   因此在受限窗口内按标签定位 MDLS，并用「结束偏移指向 MDLA」做交叉校验；
 * - MDLS v4 的骨骼记录之后、结束偏移之前仍有未知字节，解析完骨骼后直接 seek 到结束偏移。
 *
 * 所有长度、下标、父级顺序都在解析时校验；任何不一致都返回失败，由调用方退回静态贴图。
 */
#include <algorithm>
#include <cmath>
#include <utility>

#include "wallpaper/format/ByteReader.hpp"
#include "wallpaper/format/FormatError.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/MdlFile.hpp"

namespace my_dock::wallpaper::format
{
namespace
{
using detail::setFormatError;

/// 每段标签的字节数（4 字符标记 + 4 位版本号 + NUL）。
constexpr qsizetype kTagBytes = 9;

/// 顶点标志位：位置 / 法线 / 切线 / 贴图坐标。
constexpr quint32 kVertexPosition = 1U;
constexpr quint32 kVertexNormal = 2U;
constexpr quint32 kVertexTangent = 4U;
constexpr quint32 kVertexTexcoord = 8U;

/// 顶点标志位：带四骨骼蒙皮（高 16 位）。
constexpr quint32 kVertexSkin = 0x01800000U;

/// 单个顶点的固定字段字节数：位置 / 贴图坐标 / 蒙皮。
constexpr qsizetype kPositionBytes = 12;
constexpr qsizetype kUvBytes = 8;
constexpr qsizetype kSkinBytes = 32;

/// 一个三角形索引的字节数。
constexpr qsizetype kTriangleBytes = 6;

/// 一个关键帧的字节数（位置 3 + 旋转 3 + 缩放 3 个 float）。
constexpr qsizetype kKeyframeBytes = 36;

/// 定位 MDLS 时允许向后搜索的最大字节数（本机样本的未知区为 26 字节）。
constexpr qsizetype kSkeletonSearchBytes = 64;

/// 骨骼 rest 矩阵的字节数（4×4 float）。
constexpr qsizetype kRestMatrixBytes = 64;

/**
 * @brief 读一个「标记 + 四位版本号 + NUL」的段头。
 * @param reader 读取器。
 * @param tag 期望的 4 字符标记（如 `MDLV`）。
 * @param error 失败原因，可为 nullptr。
 * @return 版本号；格式不符时返回 -1 并写失败原因。
 */
qint32 readVersionedTag(ByteReader& reader, const QByteArray& tag, QString* error)
{
    const QByteArray magic = reader.cString(8);
    if (!reader.ok() || magic.size() != 8 || !magic.startsWith(tag))
    {
        setFormatError(error,
                       QStringLiteral("不是 %1 段：%2")
                           .arg(QString::fromLatin1(tag), QString::fromLatin1(magic.left(8))));
        return -1;
    }
    bool ok = false;
    const qint32 version = magic.mid(4, 4).toInt(&ok);
    if (!ok)
    {
        setFormatError(error, QStringLiteral("%1 版本号非法").arg(QString::fromLatin1(tag)));
        return -1;
    }
    return version;
}

/**
 * @brief 计算顶点步长；标志位不含位置或贴图坐标、或含未知位时返回 0。
 * @param flags 顶点标志位。
 * @return 步长（字节）；非法时 0。
 */
qsizetype vertexStride(quint32 flags)
{
    const quint32 known =
        kVertexPosition | kVertexNormal | kVertexTangent | kVertexTexcoord | kVertexSkin;
    // 两个皮肤位必须同时出现或同时缺席：只有一半时无法判断步长，按非法处理
    const quint32 skinBits = flags & kVertexSkin;
    if ((flags & known) != flags ||
        (flags & (kVertexPosition | kVertexTexcoord)) != (kVertexPosition | kVertexTexcoord) ||
        (skinBits != 0U && skinBits != kVertexSkin))
    {
        return 0;
    }
    const bool skinned = (flags & kVertexSkin) == kVertexSkin;
    return kPositionBytes + ((flags & kVertexNormal) != 0U ? 12 : 0) +
           ((flags & kVertexTangent) != 0U ? 16 : 0) + (skinned ? kSkinBytes : 0) + kUvBytes;
}

/**
 * @brief 校验并跳过 MDLV 头部，取出顶点布局标志与顶点字节数。
 * @param reader 读取器（成功时停在顶点数据起点）。
 * @param outFlags 输出：顶点布局标志位。
 * @param outVertexBytes 输出：顶点数据字节数。
 * @param outStride 输出：单个顶点步长。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool parseMeshHeader(ByteReader& reader, quint32* outFlags, quint32* outVertexBytes,
                     qsizetype* outStride, QString* error)
{
    const qint32 version = readVersionedTag(reader, QByteArrayLiteral("MDLV"), error);
    if (version < 0)
    {
        return false;
    }
    if (version != 23)
    {
        setFormatError(error, QStringLiteral("不支持的 MDLV 版本：%1").arg(version));
        return false;
    }
    // 网格标志位、两张图像的数量（本机样本都是 1）与材质路径
    const quint32 meshFlags = reader.u32();
    const quint32 imageCount = reader.u32();
    const quint32 imageFlag = reader.u32();
    Q_UNUSED(meshFlags)
    Q_UNUSED(imageCount)
    Q_UNUSED(imageFlag)
    const QByteArray material = reader.cString(kMaxMdlNameBytes);
    Q_UNUSED(material)
    if (!reader.ok())
    {
        setFormatError(error, QStringLiteral("MDLV 头部截断"));
        return false;
    }
    // 材质路径之后是 28 字节未知区（本机样本全 0），第二个标志位才是顶点布局
    if (!reader.skip(28))
    {
        setFormatError(error, QStringLiteral("MDLV 头部截断"));
        return false;
    }
    const quint32 flags = reader.u32();
    const quint32 vertexBytes = reader.u32();
    const qsizetype stride = vertexStride(flags);
    if (stride == 0)
    {
        setFormatError(
            error, QStringLiteral("MDLV 顶点标志位非法：0x%1").arg(flags, 8, 16, QLatin1Char('0')));
        return false;
    }
    if (vertexBytes == 0 || vertexBytes % static_cast<quint32>(stride) != 0U)
    {
        setFormatError(error, QStringLiteral("MDLV 顶点数据长度不自洽：%1 字节 / 步长 %2")
                                  .arg(vertexBytes)
                                  .arg(stride));
        return false;
    }
    const qsizetype vertexCount = static_cast<qsizetype>(vertexBytes) / stride;
    if (vertexCount > kMaxMdlVertices)
    {
        setFormatError(error, QStringLiteral("MDLV 顶点过多：%1").arg(vertexCount));
        return false;
    }
    // 声明的顶点字节必须真的在文件里：否则 reserve 会按声明值分配，几十字节的坏文件也能要几十 MB
    if (static_cast<qsizetype>(vertexBytes) > reader.remaining())
    {
        setFormatError(error, QStringLiteral("MDLV 顶点数据不足：声明 %1 字节，实际只剩 %2")
                                  .arg(vertexBytes)
                                  .arg(reader.remaining()));
        return false;
    }
    *outFlags = flags;
    *outVertexBytes = vertexBytes;
    *outStride = stride;
    return true;
}

/**
 * @brief 读顶点数组（位置 / 可选蒙皮 / uv）。
 * @param reader 读取器（定位在顶点数据起点）。
 * @param model 输出模型。
 * @param flags 顶点布局标志位。
 * @param vertexBytes 顶点数据字节数。
 * @param stride 单个顶点步长。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool parseMeshVertices(ByteReader& reader, MdlFile& model, quint32 flags, quint32 vertexBytes,
                       qsizetype stride, QString* error)
{
    const qsizetype vertexCount = static_cast<qsizetype>(vertexBytes) / stride;
    const bool skinned = (flags & kVertexSkin) == kVertexSkin;
    const qsizetype middleBytes = (stride - kPositionBytes - kUvBytes - (skinned ? kSkinBytes : 0));
    model.vertices.reserve(vertexCount);
    for (qsizetype index = 0; index < vertexCount; ++index)
    {
        MdlVertex vertex;
        const float x = reader.f32();
        const float y = reader.f32();
        const float z = reader.f32();
        Q_UNUSED(z)
        // 法线与切线在中间，本仓库渲染用不到，按步长跳过
        if (!reader.skip(middleBytes))
        {
            setFormatError(error, QStringLiteral("MDLV 顶点数据截断"));
            return false;
        }
        if (skinned)
        {
            // 蒙皮字段是「四个骨骼下标，然后四个权重」，不是交错存放
            for (qint32 slot = 0; slot < 4; ++slot)
            {
                vertex.bones[static_cast<size_t>(slot)] = static_cast<qint32>(reader.u32());
            }
            for (qint32 slot = 0; slot < 4; ++slot)
            {
                vertex.weights[static_cast<size_t>(slot)] = reader.f32();
            }
        }
        const float u = reader.f32();
        const float v = reader.f32();
        if (!reader.ok())
        {
            setFormatError(error, QStringLiteral("MDLV 顶点数据截断"));
            return false;
        }
        vertex.position = QPointF(x, y);
        vertex.uv = QPointF(u, v);
        model.vertices.append(vertex);
    }
    return true;
}

/**
 * @brief 读三角形索引。
 * @param reader 读取器（定位在索引段起点）。
 * @param model 输出模型。
 * @param vertexCount 顶点数（索引越界检查用）。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool parseMeshTriangles(ByteReader& reader, MdlFile& model, qsizetype vertexCount, QString* error)
{
    // vertexCount 用于索引越界检查
    const quint32 indexBytes = reader.u32();
    if (!reader.ok() || indexBytes == 0 || indexBytes % kTriangleBytes != 0U)
    {
        setFormatError(error, QStringLiteral("MDLV 索引长度非法：%1").arg(indexBytes));
        return false;
    }
    const qsizetype triangleCount = static_cast<qsizetype>(indexBytes) / kTriangleBytes;
    if (triangleCount > kMaxMdlTriangles)
    {
        setFormatError(error, QStringLiteral("MDLV 三角形过多：%1").arg(triangleCount));
        return false;
    }
    if (static_cast<qsizetype>(indexBytes) > reader.remaining())
    {
        setFormatError(error, QStringLiteral("MDLV 索引数据不足：声明 %1 字节，实际只剩 %2")
                                  .arg(indexBytes)
                                  .arg(reader.remaining()));
        return false;
    }
    model.triangles.reserve(triangleCount);
    for (qsizetype index = 0; index < triangleCount; ++index)
    {
        const quint16 a = reader.u16();
        const quint16 b = reader.u16();
        const quint16 c = reader.u16();
        if (!reader.ok() || a >= vertexCount || b >= vertexCount || c >= vertexCount)
        {
            setFormatError(error, QStringLiteral("MDLV 三角形索引越界"));
            return false;
        }
        model.triangles.append(std::array<quint16, 3>{a, b, c});
    }
    return true;
}

/**
 * @brief 解析整个 MDLV 网格段：头部、顶点、三角形。
 * @param reader 读取器（定位在 MDLV 段起点）。
 * @param model 输出模型。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool parseMesh(ByteReader& reader, MdlFile& model, QString* error)
{
    quint32 flags = 0;
    quint32 vertexBytes = 0;
    qsizetype stride = 0;
    if (!parseMeshHeader(reader, &flags, &vertexBytes, &stride, error))
    {
        return false;
    }
    if (!parseMeshVertices(reader, model, flags, vertexBytes, stride, error))
    {
        return false;
    }
    const qsizetype vertexCount = static_cast<qsizetype>(vertexBytes) / stride;
    return parseMeshTriangles(reader, model, vertexCount, error);
}

/**
 * @brief 在受限窗口内定位 MDLS 段的起始位置。
 * @param reader 读取器（定位成功时停在段头之前）。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 * @note MDLV 索引之后有 26 字节未知区，按「标签 + 四位数字 + NUL」在窗口内匹配，
 *       避免把未知区里的巧合字节当成段头。
 */
bool locateSkeleton(ByteReader& reader, QString* error)
{
    const qsizetype start = reader.position();
    const qsizetype windowBytes = qMin(reader.remaining(), kSkeletonSearchBytes + kTagBytes);
    if (windowBytes < kTagBytes)
    {
        setFormatError(error, QStringLiteral("缺少 MDLS 段"));
        return false;
    }
    const QByteArray window = reader.bytes(windowBytes);
    if (!reader.ok())
    {
        setFormatError(error, QStringLiteral("MDLV 尾部截断"));
        return false;
    }
    const QByteArray tag = QByteArrayLiteral("MDLS");
    for (qsizetype at = 0; at + kTagBytes <= window.size(); ++at)
    {
        if (window.mid(at, 4) != tag)
        {
            continue;
        }
        bool digits = true;
        for (qsizetype offset = 4; offset < 8; ++offset)
        {
            const char value = window.at(at + offset);
            digits = digits && value >= '0' && value <= '9';
        }
        if (!digits || window.at(at + 8) != '\0')
        {
            continue;
        }
        return reader.seek(start + at);
    }
    setFormatError(error, QStringLiteral("找不到 MDLS 段"));
    return false;
}

/**
 * @brief 解析 MDLS 骨架段。
 * @param reader 读取器。
 * @param bytes 原始文件字节（用于交叉校验结束偏移处的段标签）。
 * @param model 输出。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool parseSkeleton(ByteReader& reader, const QByteArray& bytes, MdlFile& model, QString* error)
{
    const qint32 version = readVersionedTag(reader, QByteArrayLiteral("MDLS"), error);
    if (version < 0)
    {
        return false;
    }
    if (version != 4)
    {
        setFormatError(error, QStringLiteral("不支持的 MDLS 版本：%1").arg(version));
        return false;
    }
    // 结束偏移：骨骼记录之后（本机样本中未知字段）到此为止，接着就是 MDLA
    const quint32 endOffset = reader.u32();
    const quint32 boneCount = reader.u32();
    if (!reader.ok() || boneCount == 0 || boneCount > static_cast<quint32>(kMaxMdlBones))
    {
        setFormatError(error, QStringLiteral("MDLS 骨骼数非法：%1").arg(boneCount));
        return false;
    }
    if (endOffset > static_cast<quint32>(reader.size()) ||
        endOffset <= static_cast<quint32>(reader.position()))
    {
        setFormatError(error, QStringLiteral("MDLS 结束偏移非法：%1").arg(endOffset));
        return false;
    }
    model.bones.reserve(static_cast<qsizetype>(boneCount));
    for (quint32 index = 0; index < boneCount; ++index)
    {
        MdlBone bone;
        bone.name = QString::fromUtf8(reader.cString(kMaxMdlNameBytes));
        reader.skip(4);  // 骨骼类型 / 标志位（本仓库不使用）
        const quint32 parent = reader.u32();
        const quint32 matrixBytes = reader.u32();
        if (!reader.ok() || matrixBytes != static_cast<quint32>(kRestMatrixBytes))
        {
            setFormatError(error, QStringLiteral("MDLS 骨骼矩阵长度非法：%1").arg(matrixBytes));
            return false;
        }
        if (parent == 0xFFFFFFFFU)
        {
            bone.parent = -1;
        }
        else if (parent < index)
        {
            bone.parent = static_cast<qint32>(parent);
        }
        else
        {
            setFormatError(
                error, QStringLiteral("MDLS 骨骼父级不先于子级：%1 → %2").arg(index).arg(parent));
            return false;
        }
        std::array<float, 16> values{};
        for (float& value : values)
        {
            value = reader.f32();
        }
        if (!reader.ok())
        {
            setFormatError(error, QStringLiteral("MDLS 骨骼矩阵截断"));
            return false;
        }
        // 文件里是行向量约定（平移在最后一行），转成 Qt 的列向量约定，调用方可直接 `rest * 点`
        bone.rest = QMatrix4x4(values[0], values[1], values[2], values[3], values[4], values[5],
                               values[6], values[7], values[8], values[9], values[10], values[11],
                               values[12], values[13], values[14], values[15])
                        .transposed();
        const QByteArray note = reader.cString(kMaxMdlNameBytes);
        Q_UNUSED(note)
        if (!reader.ok())
        {
            setFormatError(error, QStringLiteral("MDLS 骨骼记录截断"));
            return false;
        }
        model.bones.append(bone);
    }
    // v4 在骨骼记录之后还有未知字段：按结束偏移跳过，不去猜它的含义。
    // 先挡住「骨骼记录读过了结束偏移」：此时 seek 会倒回到已读过的字节，后面会被当成 MDLA
    if (reader.position() > static_cast<qsizetype>(endOffset))
    {
        setFormatError(error, QStringLiteral("MDLS 骨骼记录越界：位置 %1 > 结束偏移 %2")
                                  .arg(reader.position())
                                  .arg(endOffset));
        return false;
    }
    if (static_cast<qsizetype>(endOffset) < reader.size() &&
        bytes.mid(static_cast<qsizetype>(endOffset), 4) != QByteArrayLiteral("MDLA"))
    {
        setFormatError(error, QStringLiteral("MDLS 结束偏移没有指向 MDLA"));
        return false;
    }
    if (!reader.seek(static_cast<qsizetype>(endOffset)))
    {
        setFormatError(error, QStringLiteral("MDLS 结束偏移越界"));
        return false;
    }
    return true;
}

/**
 * @brief 解析 MDLA 动画段（缺失时视为没有动画）。
 * @param reader 读取器。
 * @param model 输出。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 * @note 文件里声明的动画多于一条时只解析第一条并置 `animationsTruncated`：本仓库样本每条模型
 *       只有一条动画，而「一条动画之后到哪里」在各版本间不一致，闭眼往后读会解析错。
 */
/**
 * @brief 读一个动画的头部字段（id / 名称 / 播放模式 / fps / 帧数）。
 * @param reader 读取器（定位在动画头起点）。
 * @param model 模型（校验轨道骨骼数用）。
 * @param animation 输出动画。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool readAnimationHeader(ByteReader& reader, const MdlFile& model, MdlAnimation* animation,
                         QString* error)
{
    animation->id = static_cast<qint32>(reader.u32());
    reader.skip(4);  // 未知字段（本机样本为 0）
    animation->name = QString::fromUtf8(reader.cString(kMaxMdlNameBytes));
    const QString mode = QString::fromUtf8(reader.cString(kMaxMdlNameBytes));
    if (mode == QStringLiteral("loop"))
    {
        animation->mode = MdlAnimationMode::Loop;
    }
    else if (mode == QStringLiteral("mirror"))
    {
        animation->mode = MdlAnimationMode::Mirror;
    }
    else if (mode == QStringLiteral("single"))
    {
        animation->mode = MdlAnimationMode::Single;
    }
    else
    {
        setFormatError(error, QStringLiteral("MDLA 播放模式未知：%1").arg(mode));
        return false;
    }
    animation->fps = reader.f32();
    const quint32 frames = reader.u32();
    reader.skip(4);  // 未知字段（本机样本为 0）
    const quint32 trackBones = reader.u32();
    if (!reader.ok() || !(animation->fps > 0.0) || frames == 0 ||
        frames > static_cast<quint32>(kMaxMdlFrames) ||
        trackBones != static_cast<quint32>(model.bones.size()))
    {
        setFormatError(error, QStringLiteral("MDLA 头部字段非法（fps %1，帧数 %2，骨骼 %3）")
                                  .arg(animation->fps)
                                  .arg(frames)
                                  .arg(trackBones));
        return false;
    }
    animation->frames = static_cast<qint32>(frames);
    return true;
}

/**
 * @brief 读全部骨骼轨道与关键帧。
 * @param reader 读取器（定位在第一条轨道起点）。
 * @param frames 动画帧数。
 * @param trackBones 轨道数（等于骨骼数）。
 * @param tracks 输出轨道列表。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 */
bool readAnimationTracks(ByteReader& reader, quint32 frames, quint32 trackBones,
                         QList<QList<MdlKeyframe>>* tracks, QString* error)
{
    for (quint32 bone = 0; bone < trackBones; ++bone)
    {
        reader.skip(4);  // 未知字段（本机样本为 0）
        const quint32 trackBytes = reader.u32();
        if (!reader.ok() || trackBytes == 0 || trackBytes % kKeyframeBytes != 0U)
        {
            setFormatError(error, QStringLiteral("MDLA 轨道长度非法：%1").arg(trackBytes));
            return false;
        }
        const qsizetype keyCount = static_cast<qsizetype>(trackBytes) / kKeyframeBytes;
        // 每轨恰好「帧数 + 1」个键（末键回绕到首键）；声明长度还要真的在文件里，
        // 否则 reserve 会按声明值分配，坏文件能要到几个 GB
        if (keyCount != static_cast<qsizetype>(frames) + 1)
        {
            setFormatError(error, QStringLiteral("MDLA 轨道关键帧数与帧数不符：%1 ≠ %2")
                                      .arg(keyCount)
                                      .arg(frames + 1));
            return false;
        }
        if (static_cast<qsizetype>(trackBytes) > reader.remaining())
        {
            setFormatError(error, QStringLiteral("MDLA 轨道数据不足：声明 %1 字节，实际只剩 %2")
                                      .arg(trackBytes)
                                      .arg(reader.remaining()));
            return false;
        }
        QList<MdlKeyframe> track;
        track.reserve(keyCount);
        for (qsizetype key = 0; key < keyCount; ++key)
        {
            MdlKeyframe frame;
            const float x = reader.f32();
            const float y = reader.f32();
            const float z = reader.f32();
            Q_UNUSED(z)
            const float rx = reader.f32();
            const float ry = reader.f32();
            const float angle = reader.f32();
            Q_UNUSED(rx)
            Q_UNUSED(ry)
            const float sx = reader.f32();
            const float sy = reader.f32();
            const float sz = reader.f32();
            Q_UNUSED(sz)
            if (!reader.ok() || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(angle) ||
                !std::isfinite(sx) || !std::isfinite(sy))
            {
                setFormatError(error, QStringLiteral("MDLA 关键帧数据非法"));
                return false;
            }
            frame.position = QPointF(x, y);
            frame.angle = angle;
            frame.scale = QPointF(sx, sy);
            track.append(frame);
        }
        tracks->append(track);
    }
    return true;
}

/**
 * @brief 解析 MDLA 动画段；只保留第一条动画，其余跳过并置 truncated 标记。
 * @param reader 读取器（定位在 MDLA 段起点）。
 * @param model 输出模型。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true。
 * @note 没有动画段是合法文件：直接返回 true，不置错误。
 */
bool parseAnimations(ByteReader& reader, MdlFile& model, QString* error)
{
    if (reader.remaining() < kTagBytes)
    {
        return true;  // 没有动画段：只有网格与骨架也是合法文件
    }
    const QByteArray header = reader.bytes(kTagBytes);
    if (!reader.ok() || !header.startsWith(QByteArrayLiteral("MDLA")))
    {
        // 未知尾部：不影响网格与骨架，按「没有动画」处理
        return true;
    }
    if (!reader.seek(reader.position() - kTagBytes))
    {
        setFormatError(error, QStringLiteral("MDLA 定位失败"));
        return false;
    }
    const qint32 version = readVersionedTag(reader, QByteArrayLiteral("MDLA"), error);
    if (version < 0)
    {
        return false;
    }
    if (version != 6)
    {
        setFormatError(error, QStringLiteral("不支持的 MDLA 版本：%1").arg(version));
        return false;
    }
    reader.skip(4);  // 未知字段（本机样本为 0）
    const quint32 animationCount = reader.u32();
    if (!reader.ok())
    {
        setFormatError(error, QStringLiteral("MDLA 头部截断"));
        return false;
    }
    model.animationCount = static_cast<qint32>(animationCount);
    if (animationCount == 0)
    {
        return true;
    }
    if (animationCount > static_cast<quint32>(kMaxMdlAnimations))
    {
        setFormatError(error, QStringLiteral("MDLA 动画数过多：%1").arg(animationCount));
        return false;
    }
    MdlAnimation animation;
    if (!readAnimationHeader(reader, model, &animation, error))
    {
        return false;
    }
    if (!readAnimationTracks(reader, static_cast<quint32>(animation.frames),
                             static_cast<quint32>(model.bones.size()), &animation.tracks, error))
    {
        return false;
    }
    model.animations.append(animation);
    if (animationCount > 1)
    {
        model.animationsTruncated = true;
    }
    return true;
}
}  // namespace

std::optional<MdlFile> parseMdlFile(const QByteArray& bytes, QString* error)
{
    if (bytes.isEmpty())
    {
        setFormatError(error, QStringLiteral("模型文件为空"));
        return std::nullopt;
    }
    ByteReader reader(bytes);
    MdlFile model;
    if (!parseMesh(reader, model, error))
    {
        return std::nullopt;
    }
    if (!locateSkeleton(reader, error) || !parseSkeleton(reader, bytes, model, error))
    {
        return std::nullopt;
    }
    if (!parseAnimations(reader, model, error))
    {
        return std::nullopt;
    }
    // 骨架解析完才能校验顶点的骨骼下标（文件里是 uint32，0xFFFFFFFF 会变成 -1）与权重
    const qsizetype boneCount = model.bones.size();
    for (const MdlVertex& vertex : std::as_const(model.vertices))
    {
        for (size_t slot = 0; slot < vertex.bones.size(); ++slot)
        {
            const qint32 bone = vertex.bones.at(slot);
            if (bone < 0 || bone >= boneCount)
            {
                setFormatError(error, QStringLiteral("顶点引用了不存在的骨骼：%1（共 %2 根）")
                                          .arg(bone)
                                          .arg(boneCount));
                return std::nullopt;
            }
            if (!std::isfinite(vertex.weights.at(slot)))
            {
                setFormatError(error, QStringLiteral("顶点权重不是有限值"));
                return std::nullopt;
            }
        }
    }
    return model;
}
}  // namespace my_dock::wallpaper::format
