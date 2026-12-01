/**
 * @file   TexFile.hpp
 * @brief  Wallpaper Engine `.tex` 纹理：解析 TEXV / TEXI / TEXB（/ TEXS）头与 mip 数据。
 *
 * @details
 * 格式事实交叉参考 RePKG 与 dsh-wallpaper-engine 的 `lib/scene-manifest.js`（均为 MIT）：
 * - magic 是 NUL 结尾的 8 字符字符串（磁盘上 9 字节）：`TEXV000x`、`TEXI000x`、`TEXB000x`；
 * - TEXI 给出像素格式、标志位、纹理尺寸与图像实际尺寸（纹理可能是 2 的幂补齐过的）；
 * - TEXB0002+ 的每级 mip 带 LZ4 压缩标志与解压后字节数；TEXB0004 带 FreeImage 格式字段，
 *   未知 FreeImage 格式 + 视频标志表示内嵌 MP4；
 * - 标志位 bit2 表示 GIF，随后有 TEXS 帧表。
 *
 * @note
 * - 块压缩数据（BC1 / BC2 / BC3）解析成按块行排列的字节后可直接交给 rhi 上传；
 *   桌面 GPU 不支持块压缩时用 `decodeBlockCompressed()` 在 CPU 侧解成 RGBA8。
 * - FreeImage 封装的图像（PNG / JPEG 数据嵌在 TEX 里）以 `encodedImage` 形式交出，
 *   由调用方用 `QImage::loadFromData()` 解码。
 */
#pragma once

#include <QByteArray>
#include <QList>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <optional>

namespace my_dock::wallpaper::format
{
/**
 * @brief TEX 的像素格式（TEXI 头里的格式字段）。
 */
enum class TexPixelFormat : qint32
{
    Rgba8888 = 0,  ///< 未压缩 RGBA
    Dxt5 = 4,      ///< BC3
    Dxt3 = 6,      ///< BC2
    Dxt1 = 7,      ///< BC1
    Rg88 = 8,      ///< 双通道
    R8 = 9,        ///< 单通道
    Unknown = -1   ///< 未识别（解析器把其他值都归到这里）
};

/**
 * @brief 一级 mip。
 */
struct TexMip
{
    QSize size;         ///< 像素尺寸
    QByteArray pixels;  ///< 已解压的像素数据（块压缩格式按块行排列）
};

/**
 * @brief 一张图像（普通纹理只有一张，GIF 有多张）。
 */
struct TexImage
{
    QList<TexMip> mips;       ///< 下标即 mip 级别
    QByteArray encodedImage;  ///< FreeImage 封装的 PNG / JPEG 原始字节；非空时 `mips` 为空
};

/**
 * @brief GIF 动画纹理的一帧（来自 TEXS 帧表）。
 * @note 坐标单位是像素，指向 `images[imageId]` 第 0 级 mip 里的子矩形；
 *       width / height 可以为负，表示该方向翻转采样（与文件原值一致，不做规范化）。
 */
struct TexFrame
{
    qint32 imageId{0};    ///< 帧所在图像下标（`TexFile::images`）
    qreal durationMs{0};  ///< 帧显示时长（毫秒，文件里是秒，解析时换算）
    qreal x{0};           ///< 子矩形左上角 x
    qreal y{0};           ///< 子矩形左上角 y
    qreal width{0};       ///< 子矩形宽（可为负）
    qreal widthY{0};      ///< 宽向量的 y 分量（旋转帧，通常为 0）
    qreal heightX{0};     ///< 高向量的 x 分量（旋转帧，通常为 0）
    qreal height{0};      ///< 子矩形高（可为负）
};

/**
 * @brief 解析后的纹理。
 */
struct TexFile
{
    QString containerVersion;                        ///< TEXV 版本（如 `TEXV0005`）
    QString imageContainerVersion;                   ///< TEXB 版本（如 `TEXB0003`）
    TexPixelFormat format{TexPixelFormat::Unknown};  ///< 像素格式
    quint32 flags{0};                                ///< TEXI 标志位原值
    QSize textureSize;                               ///< 纹理尺寸（可能补齐到 2 的幂）
    QSize imageSize;                                 ///< 图像实际尺寸（采样时用它裁 UV）
    QList<TexImage> images;                          ///< 图像列表
    bool isVideoMp4{false};                          ///< TEXB0004 标出的内嵌 MP4
    QByteArray embeddedVideo;                        ///< `isVideoMp4` 时的 MP4 原始字节
    QList<TexFrame> frames;                          ///< GIF 动画的帧表（TEXS）；非动画纹理为空

    /// @brief 是否是 GIF 动画纹理。
    bool isAnimated() const
    {
        return (flags & 0x4U) != 0U;
    }
};

/**
 * @brief 解析一个 `.tex` 文件。
 * @param bytes 文件字节（通常来自 `PkgArchive::read()`）。
 * @param error 失败原因，可为 nullptr。
 * @return 纹理；magic 不对、尺寸越界、mip 数据越界或解压失败返回 `nullopt`。
 */
std::optional<TexFile> parseTexFile(const QByteArray& bytes, QString* error);

/**
 * @brief 在 CPU 侧把 BC1 / BC2 / BC3 块数据解成 RGBA8（GPU 不支持块压缩时的回退）。
 * @param format `TexPixelFormat::Dxt1`、`TexPixelFormat::Dxt3` 或 `TexPixelFormat::Dxt5`。
 * @param size 像素尺寸。
 * @param blocks 块数据。
 * @param error 失败原因，可为 nullptr。
 * @return 紧密排列的 RGBA8；格式不支持或数据长度不符返回 `nullopt`。
 */
std::optional<QByteArray> decodeBlockCompressed(TexPixelFormat format, QSize size,
                                                const QByteArray& blocks, QString* error);
}  // namespace my_dock::wallpaper::format
