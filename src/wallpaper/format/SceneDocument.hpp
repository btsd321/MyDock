/**
 * @file   SceneDocument.hpp
 * @brief  Wallpaper Engine `scene.json` 的值模型：相机、全局参数、对象树。
 *
 * @details
 * 只为渲染器用到的字段建模，其余字段原样留在 `extra`（QJsonObject）里，需要时从中读取，
 * 不必改解析签名：
 * - `camera`：center / eye / up；
 * - `general`：清屏色、正交投影宽高、是否启用 bloom 等；
 * - `objects`：图层对象（image）、粒子、文字、音频等；渲染器不支持的对象类型按 `kind` 跳过。
 *
 * @note
 * - WE 的向量以空格分隔的字符串存放（`"0.5 0.5 0.5"`），解析器统一转成 QVector3D；
 *   个别字段可能是带 `value` 的用户属性对象（`{"user": "...", "value": ...}`），取 `value`。
 * - 对象数受 `kMaxSceneObjects` 限制；文档大小受 `kMaxJsonDocumentBytes` 限制。
 */
#pragma once

#include <QByteArray>
#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <optional>

#include <QVector2D>
#include <QVector3D>

#include "wallpaper/format/ParticleDocument.hpp"

namespace my_dock::wallpaper::format
{
/**
 * @brief 场景相机。
 */
struct SceneCamera
{
    QVector3D center{0.0F, 0.0F, -1.0F};  ///< 观察点
    QVector3D eye{0.0F, 0.0F, 0.0F};      ///< 相机位置
    QVector3D up{0.0F, 1.0F, 0.0F};       ///< 上方向
};

/**
 * @brief 场景全局参数。
 */
struct SceneGeneral
{
    QColor clearColor{179, 179, 179};  ///< 清屏色（`clearcolor`，默认 0.7 灰）
    bool clearEnabled{true};           ///< 是否清屏
    QSize orthogonalSize;              ///< 正交投影宽高（`orthogonalprojection`）；空表示透视
    bool bloom{false};                 ///< 是否启用 bloom（`general.bloom`）
    QJsonObject extra;                 ///< 其余未建模字段
};

/**
 * @brief 场景对象类型。
 */
enum class SceneObjectKind : qint32
{
    Image = 0,     ///< 图层（带材质与效果）
    Particle = 1,  ///< 粒子系统
    Text = 2,      ///< 文字
    Sound = 3,     ///< 音频（不渲染）
    Light = 4,     ///< 光源
    Unknown = 99   ///< 未识别
};

/**
 * @brief 对象上挂的一个效果（effect）。
 */
struct SceneEffect
{
    QString file;        ///< effect json 路径（包内或 WE assets 下）
    qint32 id{0};        ///< 效果 id
    bool visible{true};  ///< 是否启用
    QJsonObject passes;  ///< 每个 pass 的覆盖参数（combos / constantshadervalues / textures）原文
    QJsonArray
        passesList;  ///< 同一份 pass 覆盖参数按文件顺序排列（数组原文），按下标访问时优先用它
    QList<QJsonObject> passList;  ///< 同一份覆盖参数按文件里的数组顺序排列，下标即 pass 序号
};

/**
 * @brief 对象的动画层（`animationlayers[]`）：引用模型里的动画并给出播放参数。
 */
struct SceneAnimationLayer
{
    qint32 animation{0};   ///< 引用的动画 id（与 MDLA 的 id 对应）
    qreal rate{1.0};       ///< 播放速度倍率
    qreal blend{1.0};      ///< 覆盖下层的权重 0..1
    bool additive{false};  ///< true 时把相对 rest 的变化叠加到下层，而不是替换
    bool visible{true};    ///< 是否启用（编辑器里可以关掉单层）
};

/**
 * @brief 场景里的一个对象。
 */
struct SceneObject
{
    qint32 id{0};                                    ///< 对象 id
    QString name;                                    ///< 名称
    SceneObjectKind kind{SceneObjectKind::Unknown};  ///< 类型
    QString image;     ///< image 对象引用的模型 json（`models/xxx.json`）
    QString particle;  ///< particle 对象引用的粒子 preset（`particles/presets/xxx.json`）
    /// 粒子实例覆盖：WE 只在粒子对象上用它，其它类型上出现时照样保留，下游只读粒子分支
    ParticleInstanceOverride particleInstance;
    QVector3D origin;                            ///< 位置
    QVector3D angles;                            ///< 欧拉角（弧度）
    QVector3D scale{1.0F, 1.0F, 1.0F};           ///< 缩放
    QVector2D size;                              ///< 尺寸（像素），未给出为 0
    QColor color{Qt::white};                     ///< 颜色乘子
    qreal alpha{1.0};                            ///< 透明度
    bool visible{true};                          ///< 是否可见
    qint32 parent{-1};                           ///< 父对象 id，-1 表示根
    QList<SceneEffect> effects;                  ///< 效果链（按文档顺序）
    QList<SceneAnimationLayer> animationLayers;  ///< 动画层（按文档顺序叠加：非 additive 层按 blend
                                                 ///< 覆盖，additive 层叠加相对 rest 的变化）
    QJsonObject extra;                           ///< 其余未建模字段
};

/**
 * @brief 解析后的 `scene.json`。
 */
struct SceneDocument
{
    SceneCamera camera;          ///< 相机
    SceneGeneral general;        ///< 全局参数
    QList<SceneObject> objects;  ///< 对象（文档顺序即绘制顺序）
};

/**
 * @brief 解析 `scene.json`。
 * @param json 文件字节。
 * @param error 失败原因，可为 nullptr。
 * @return 文档；JSON 无效、超过大小 / 对象数上限时返回 `nullopt`。
 * @note 单个对象字段缺失或类型不对不算失败：取默认值并继续，避免一个坏对象让整张壁纸失效。
 */
std::optional<SceneDocument> parseSceneDocument(const QByteArray& json, QString* error);
}  // namespace my_dock::wallpaper::format
