/**
 * @file   SkinJson.hpp
 * @brief  皮肤 JSON 解析的 render 内部接口：读 skin.json、校验字段、构造 SkinSpec。
 *
 * @details
 * 仅供 render 层内部使用（SkinLoader 调用），**不是**对外契约：对外的公开入口只有
 * SkinLoader.hpp 里的五个静态方法。拆出本文件是为了让 SkinLoader.cpp 只负责目录定位
 * 与扫描，两个实现文件都控制在 600 行以内。
 *
 * @note
 * - 所有函数都不抛异常，失败分两档：整体失败（文件缺失 / 过大 / JSON 损坏 / 顶层不是
 *   对象）写 `error` 并返回默认皮肤；局部降级只写 `mydock.skin` 的 qCWarning，
 *   `error` 保持空串。
 * - 显示名统一走 normalizedDisplayName()，保证 availableSkins() 列出的名字与真正加载
 *   出来的 SkinSpec::displayName 完全一致。
 *
 * @warning 不要在本文件里加对外 API，外部模块应当只依赖 SkinLoader.hpp。
 */

#pragma once

#include <QJsonObject>
#include <QLoggingCategory>
#include <QString>

#include "render/Skin.hpp"

/// 皮肤数据层的统一日志 category，定义在 SkinLoader.cpp。
Q_DECLARE_LOGGING_CATEGORY(lcSkin)

namespace my_dock::render::detail
{
/// 皮肤标识与显示名的字符上限（docs/skin-format.md §2）。
constexpr qint32 kMaxIdLength = 64;

/**
 * @brief 写入错误描述（调用方未请求错误文本时静默忽略）。
 * @param error 可选的错误输出参数。
 * @param message 错误描述；传空串表示清空上一次的错误。
 */
inline void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 统一 skin.json 里的显示名写法。
 * @param rawName skin.json 的 name 字段，可以为空。
 * @param fallbackId 显示名缺失时使用的 id（目录名）。
 * @return 去掉首尾空白后非空的 name；为空时返回 fallbackId；
 *         超过 kMaxIdLength 时截断并记 warning。
 * @note availableSkins() 与 loadFromDirectory() 共用本函数，避免菜单显示名与加载结果不一致。
 */
QString normalizedDisplayName(const QString& rawName, const QString& fallbackId);

/**
 * @brief 读取并解析皮肤目录下的 skin.json。
 * @param baseDirectory 皮肤目录（`:/skins/<id>` 资源路径或绝对路径）。
 * @param root 输出的顶层 JSON 对象。
 * @param error 可选的错误输出参数。
 * @return 文件存在、未超大小上限、可读、JSON 合法且顶层是对象时返回 true；
 *         否则返回 false 并已写入 error。
 * @note 这是整个皮肤唯一的「整体失败」入口，其余校验都只降级单个字段或单个方向。
 */
bool readSkinObject(const QString& baseDirectory, QJsonObject& root, QString* error);

/**
 * @brief 从已解析的顶层对象构造 SkinSpec。
 * @param root skin.json 的顶层对象。
 * @param directoryName 皮肤目录名，作为 id 的权威来源。
 * @param baseDirectory 皮肤目录，用于解析图片路径。
 * @return 合并了默认值的皮肤描述；所有非法字段都已降级并记 warning。
 */
SkinSpec specFromObject(const QJsonObject& root, const QString& directoryName,
                        const QString& baseDirectory);

/**
 * @brief 从皮肤目录的 skin.json 里取显示名，读不到时退回目录名。
 * @param directory 皮肤目录（资源路径或绝对路径）。
 * @return 显示名；没有 skin.json、配置过大、解析失败或 name 为空时返回目录名。
 * @note 枚举皮肤不应因为一个坏皮肤整体失败，所以这里不写 error，只记日志。
 */
QString readDisplayName(const QString& directory);
}  // namespace my_dock::render::detail
