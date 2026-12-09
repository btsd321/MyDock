/**
 * @file   MdlFile.hpp
 * @brief  Wallpaper Engine 场景 puppet 模型（`.mdl`）：MDLV 网格、MDLS 骨架、MDLA 动画。
 *
 * @details
 * 一个 `.mdl` 里 `MDLV`（网格）与 `MDLS`（骨架）必有，`MDLA`（动画）可以没有（静态 puppet）；
 * 每段自带 9 字节标签（4 字符标记 + 4 位版本号 + NUL）：
 * - `MDLV`：顶点标志位、材质路径、顶点数组（位置 / uv / 四骨骼索引与权重）与三角形索引；
 * - `MDLS`：骨骼数、每根骨骼的名称、父级下标与 rest 矩阵（4×4）；
 * - `MDLA`：动画 id、名称、播放模式（`loop` / `mirror` / `single`）、fps、帧数与每骨关键帧。
 *
 * 格式事实来源（均为公开实现 / 逆向笔记，本仓库只取结构事实、不抄代码）：
 * - apolline-scene 的 `puppet.rs`（Rust 清洁室实现，覆盖 MDLV v13–23、MDLS v1–3、MDLA）：
 *   <https://docs.rs/apolline-scene/latest/src/apolline_scene/puppet.rs.html>
 * - linux-wallpaperengine 的 `docs/rendering/MDL_FILES.md`（10 编辑器模板与字段命名）。
 *
 * 本仓库按本机创意工坊样本（`MDLV v23` / `MDLS v4` / `MDLA v6`）实测确认：
 * - 顶点步长由标志位决定：位置 12 + 法线 12 + 切线 16 + 蒙皮 32 + uv 8，本样本为 80 字节；
 * - `MDLS` 头里的结束偏移等于 `MDLA` 的起始位置，可用来跳过未知字段；
 * - 每骨关键帧 36 字节（位置 3 + 旋转 3 + 缩放 3），键数 = 帧数 + 1（末键回绕到首键）。
 *
 * @note 纯 CPU 逻辑，只依赖 QtCore / QtGui 值类型，可无渲染设备单测；不含任何渲染状态。
 */
#pragma once

#include <QByteArray>
#include <QList>
#include <QMatrix4x4>
#include <QPointF>
#include <QString>
#include <QtGlobal>
#include <array>
#include <optional>

namespace my_dock::wallpaper::format
{
/**
 * @brief 动画播放模式（MDLA 里的模式字符串）。
 */
enum class MdlAnimationMode : qint32
{
    Loop,    ///< 首尾循环
    Mirror,  ///< 正放再倒放
    Single   ///< 只放一次并停在末帧
};

/**
 * @brief 一个蒙皮顶点。
 * @note 骨骼下标与权重的有效性由解析器在骨架解析完成后统一校验：下标都落在骨骼表内、
 *       权重都是有限值；权重之和由文件给出，解析器不重新归一化。
 */
struct MdlVertex
{
    QPointF position;                 ///< 位置（文件原值，图片中心为原点、y 轴向上，单位像素）
    QPointF uv;                       ///< 贴图坐标（图片左上角为 0,0，右上为 1,0）
    std::array<qint32, 4> bones{};    ///< 四根影响骨骼的下标；权重为 0 的位置填 0
    std::array<qreal, 4> weights{};   ///< 四根骨骼的权重（文件原值；未蒙皮时全为 0）
};

/**
 * @brief 一根骨骼。
 */
struct MdlBone
{
    QString name;        ///< 骨骼名（编辑器显示用；可能为空）
    qint32 parent{-1};   ///< 父级下标；-1 表示根骨骼
    /// rest 矩阵，已转成 Qt 的列向量约定（平移在最后一列），可直接用 `rest * 点` 变换
    QMatrix4x4 rest;
};

/**
 * @brief 一根骨骼在某一帧上的姿势。
 */
struct MdlKeyframe
{
    QPointF position;              ///< 相对父级的平移（像素）
    qreal angle{0.0};              ///< 相对父级的旋转（弧度）
    QPointF scale{1.0, 1.0};       ///< 相对父级的缩放
};

/**
 * @brief 一条动画。
 */
struct MdlAnimation
{
    qint32 id{0};                              ///< 动画 id（与 scene.json 的 animation 对应）
    QString name;                              ///< 动画名（编辑器显示用）
    qreal fps{0.0};                            ///< 帧率（帧/秒）
    qint32 frames{0};                          ///< 帧数
    MdlAnimationMode mode{MdlAnimationMode::Loop};  ///< 播放模式
    /// 每根骨骼的关键帧轨道；`tracks[bone][frame]`。每轨恰好 `frames + 1` 个键（末键回绕到首键，
    /// 解析器对键数不等的文件判失败）
    QList<QList<MdlKeyframe>> tracks;
};

/**
 * @brief 一个解析好的 puppet 模型。
 */
struct MdlFile
{
    QList<MdlVertex> vertices;                    ///< 顶点
    QList<std::array<quint16, 3>> triangles;      ///< 三角形（顶点下标）
    QList<MdlBone> bones;                         ///< 骨骼（父级一定排在子级之前）
    QList<MdlAnimation> animations;               ///< 动画；文件没有 MDLA 时为空
    qint32 animationCount{0};                     ///< 文件里声明的动画数
    bool animationsTruncated{false};              ///< 声明多于 1 条、只解析了第一条
};

/**
 * @brief 解析 puppet 模型文件。
 * @param bytes `.mdl` 文件内容。
 * @param error 失败原因，可为 nullptr。
 * @return 解析结果；版本不支持、结构越界、索引或父级不合法时返回 `nullopt`。
 * @note 只处理本仓库实测覆盖的 `MDLV v23` / `MDLS v4` / `MDLA v6`；其他版本按「不支持」返回，
 *       由调用方退回静态贴图并记一次告警，避免拿未验证的布局去猜。
 * @note `animations` 可能为空（没有 MDLA 段的静态 puppet），调用方取第一条前必须判断非空。
 */
std::optional<MdlFile> parseMdlFile(const QByteArray& bytes, QString* error);
}  // namespace my_dock::wallpaper::format
