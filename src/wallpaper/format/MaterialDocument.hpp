/**
 * @file   MaterialDocument.hpp
 * @brief  Wallpaper Engine 模型 / 材质 / effect json 的值模型。
 *
 * @details
 * 三类文件的引用链：scene.json 的 image 对象 → `models/*.json`（模型，指向材质）→
 * `materials/*.json`（材质，一个或多个 pass）→ 每个 pass 指定 shader、混合模式、combo 与纹理。
 * effect json（`effects/<名字>/effect.json`）再引用自己的材质 pass 链与 FBO 声明。
 * 本文件只做 JSON → 值的映射，不解析 shader 源码（见 `scene/ShaderSource.hpp`）。
 *
 * @note 字段缺失取默认值；数组元素类型不对就跳过该元素，不让整份材质失败。
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <optional>

namespace my_dock::wallpaper::format
{
/**
 * @brief 模型文件（`models/*.json`）。
 */
struct ModelDocument
{
    QString material;         ///< 材质 json 路径
    QString puppet;           ///< 骨骼动画文件（`models/*_puppet.mdl`）；空表示普通图片图层
    bool fullscreen{false};   ///< 是否全屏四边形
    bool passthrough{false};  ///< 是否直通（不参与合成）
    qint32 width{0};          ///< 宽（像素），0 表示跟随纹理
    qint32 height{0};         ///< 高（像素）
};

/**
 * @brief 材质的一个 pass。
 */
struct MaterialPass
{
    QString shader;                                   ///< shader 名（不含扩展名）
    QString blending{QStringLiteral("translucent")};  ///< 混合模式原文
    QString cullMode{QStringLiteral("nocull")};       ///< 剔除模式原文
    QString depthTest{QStringLiteral("disabled")};    ///< 深度测试原文
    QString depthWrite{QStringLiteral("disabled")};   ///< 深度写入原文
    QStringList textures;                  ///< 纹理槽（下标即槽号，空串表示该槽由上游 FBO 填）
    QHash<QString, qint32> combos;         ///< combo 宏
    QHash<QString, QJsonValue> constants;  ///< 常量 uniform（`constantshadervalues`）原值
    QString target;                        ///< effect pass 的输出 FBO 名；空表示默认链
    QHash<qint32, QString> binds;          ///< effect pass 的纹理槽 → FBO 名绑定
};

/**
 * @brief 材质文件（`materials/*.json`）。
 */
struct MaterialDocument
{
    QList<MaterialPass> passes;  ///< pass 列表（按顺序执行）
};

/**
 * @brief effect 声明的一个 FBO。
 */
struct EffectFbo
{
    QString name;                                ///< FBO 名
    qint32 scale{1};                             ///< 相对分辨率的缩小倍数
    QString format{QStringLiteral("rgba8888")};  ///< 格式原文
};

/**
 * @brief effect 文件（`effects/<名字>/effect.json`）。
 */
struct EffectDocument
{
    QString name;                       ///< effect 名
    QList<QString> passMaterials;       ///< 每个 pass 引用的材质 json
    QList<MaterialPass> passOverrides;  ///< 每个 pass 在 effect 层的覆盖（target / bind 等）
    QList<EffectFbo> fbos;              ///< 声明的中间 FBO
};

/**
 * @brief 解析模型 json。
 * @param json 文件字节。
 * @param error 失败原因，可为 nullptr。
 * @return 模型；JSON 无效或超过大小上限返回 `nullopt`。
 */
std::optional<ModelDocument> parseModelDocument(const QByteArray& json, QString* error);

/**
 * @brief 解析材质 json。
 * @param json 文件字节。
 * @param error 失败原因，可为 nullptr。
 * @return 材质；JSON 无效或没有任何 pass 时返回 `nullopt`。
 */
std::optional<MaterialDocument> parseMaterialDocument(const QByteArray& json, QString* error);

/**
 * @brief 解析 effect json。
 * @param json 文件字节。
 * @param error 失败原因，可为 nullptr。
 * @return effect；JSON 无效返回 `nullopt`。
 */
std::optional<EffectDocument> parseEffectDocument(const QByteArray& json, QString* error);
}  // namespace my_dock::wallpaper::format
