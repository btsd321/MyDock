/**
 * @file   ParticleDocument.hpp
 * @brief  WE 场景粒子 preset（`particles/presets/*.json`）的值模型与解析入口，另含
 *         纹理 `.tex-json` 里的雪碧图帧数解析。
 *
 * @details
 * 一个粒子系统由五部分组成，键名都是单数形式（`emitter` / `initializer` / `operator` /
 * `renderer`，且都是数组）：
 * - `material`：粒子材质 json（里面指定 shader 与雪碧图纹理），
 * - `emitter[]`：在哪生成、生成多快（`rate`）、生成半径（`distancemin` / `distancemax`），
 * - `initializer[]`：生成时的初始属性（寿命、尺寸、速度、颜色、旋转等），
 * - `operator[]`：每帧对粒子做的演化（移动、淡入淡出、角速度等），
 * - `renderer[]`：怎么画（`sprite` / `rope` / `beam` 等）。
 *
 * 各 initializer / operator 的参数随类型不同（`min` / `max` / `exponent` / `scale` / `speedmin`
 * 等），本层只按名字与原始参数保留，语义由 `scene::ParticleSystem` 解释；这样新增一种算子不需要
 * 改解析器。
 *
 * @note 数量上限见 `FormatLimits.hpp`（发射器、初始化器 / 算子条目、粒子总数）；超出即判定文件
 *       损坏或恶意，返回失败而不是截断。字段缺失取默认值，非对象数组元素跳过；
 * rate 按 kMaxParticleRate 钳制（它驱动逐颗生成的循环，不能交给不可信内容决定）。
 */
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <optional>

#include <QVector3D>

namespace my_dock::wallpaper::format
{
/**
 * @brief 一个发射器（`emitter[]` 的一项）。
 */
struct ParticleEmitter
{
    QString name;                            ///< 类型名（`sphererandom` 等）
    qint32 id{0};                            ///< 文件里的 id
    QVector3D origin;                        ///< 发射原点（像素，y 向上）
    QVector3D directions{1.0F, 1.0F, 1.0F};  ///< 方向范围（按轴缩放）
    qreal rate{0.0};                         ///< 每秒生成的粒子数
    qreal distanceMin{0.0};                  ///< 生成位置到原点的最小距离
    qreal distanceMax{0.0};                  ///< 生成位置到原点的最大距离
    QJsonObject extra;                       ///< 未建模字段
};

/**
 * @brief 一个初始化器（`initializer[]` 的一项）。
 */
struct ParticleInitializer
{
    QString name;        ///< 类型名（`lifetimerandom` 等）
    qint32 id{0};        ///< 文件里的 id
    QJsonObject values;  ///< 该类型的参数原文（`min` / `max` / `exponent` / `scale` 等）
    QJsonObject extra;   ///< 除 `name` / `id` 之外的字段，等同 `values`
};

/**
 * @brief 一个算子（`operator[]` 的一项）。
 */
struct ParticleOperator
{
    QString name;        ///< 类型名（`movement` / `alphafade` 等）
    qint32 id{0};        ///< 文件里的 id
    QJsonObject values;  ///< 该类型的参数原文
    QJsonObject extra;   ///< 除 `name` / `id` 之外的字段，等同 `values`
};

/**
 * @brief 粒子实例覆盖（场景对象上的 `instanceoverride`）：乘到 preset 对应参数上的倍率。
 * @note 语义与 WE 的 `IParticleSystemInstance` 一致：每个因子都乘到初始化器 / 算子上，1.0 表示
 *       该项不改。`count` 乘粒子数上限，`rate` 乘每秒生成量，`lifetime` / `size` / `speed` 分别
 *       乘寿命、尺寸与初速度，`alpha` 乘整体透明度。
 */
struct ParticleInstanceOverride
{
    qreal alpha{1.0};     ///< 透明度倍率
    qreal count{1.0};     ///< 最大粒子数倍率
    qreal lifetime{1.0};  ///< 寿命倍率
    qreal rate{1.0};      ///< 每秒生成量倍率
    qreal size{1.0};      ///< 尺寸倍率
    qreal speed{1.0};     ///< 速度倍率
};

/**
 * @brief 一个粒子 preset。
 */
struct ParticlePreset
{
    QString material;                 ///< 粒子材质 json 路径（如 `materials/presets/leaves5.json`）
    QString animationMode;            ///< 雪碧图动画模式原文（如 `randomframe`）
    qreal startTime{0.0};             ///< 预先模拟的秒数（让打开时就有粒子在空中）
    qreal sequenceMultiplier{1.0};    ///< 雪碧图序列倍率
    qint32 maxCount{0};               ///< 粒子数上限
    QList<ParticleEmitter> emitters;  ///< 发射器（按文档顺序）
    QList<ParticleInitializer> initializers;  ///< 初始化器（按文档顺序，逐条执行）
    QList<ParticleOperator> operators;        ///< 算子（按文档顺序，每帧逐条执行）
    QStringList renderers;                    ///< 渲染器名（缺省为 `sprite`）
    QJsonObject extra;                        ///< 其余未建模字段
};

/**
 * @brief 解析粒子 preset。
 * @param json 文件字节（UTF-8）。
 * @param error 失败原因；可为 nullptr。
 * @return 解析结果；`material` 为空、`maxcount` 不在 1..`kMaxParticles`、条目数超限或 JSON
 *         结构不对时返回 `std::nullopt`。
 */
std::optional<ParticlePreset> parseParticlePreset(const QByteArray& json, QString* error);

/**
 * @brief 雪碧图信息（`.tex-json` 的 `spritesheetsequences[0]`）。
 */
struct SpriteSheetInfo
{
    qint32 frames{1};       ///< 帧数（1 表示单帧，不播动画）
    QSizeF frameSize;       ///< 单帧的像素尺寸（`width` / `height`）；缺字段时为空
    qreal frameRatio{1.0};  ///< 单帧的 高/宽（粒子四边形长宽比）；判断不出时为 1.0
};

/**
 * @brief 解析 `.tex-json` 里的雪碧图信息。
 * @param json `.tex-json` 文件字节。
 * @return 帧数与单帧长宽比；`frames` 钳在 1..`kMaxTexImages`。`width` / `height` 是整张图尺寸，
 *         `width` / `height` 是**单帧**像素尺寸（不是整图尺寸），整图按 `textureSize / frameSize`
 *         排成网格；缺少尺寸字段时 `frameSize` 为空、`frameRatio` 取 1.0（按正方形贴图处理）。
 */
SpriteSheetInfo parseSpriteSheetInfo(const QByteArray& json);

/**
 * @brief 解析 `.tex-json` 侧写的雪碧图帧数。
 * @param json `.tex-json` 文件字节。
 * @return `spritesheetsequences[0].frames`（钳在 1..`kMaxTexImages`）；缺字段或结构不对时返回 1
 *         （按单帧处理）。
 */
qint32 parseSpriteSheetFrames(const QByteArray& json);
}  // namespace my_dock::wallpaper::format
