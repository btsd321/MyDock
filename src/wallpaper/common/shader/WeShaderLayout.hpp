/**
 * @file   WeShaderLayout.hpp
 * @brief  WE 着色器声明扫描与 std140 布局：声明解析、阶段扫描、uniform 合并与块生成。
 *
 * @details
 * 从 WeShaderTranslator.cpp 拆出来的纯函数协作者：只处理「已求值条件编译」的源码文本
 * 与 QJsonObject 注解，不碰渲染设备、不碰缓存。翻译流程按顺序调用
 * scanStage() → layoutUniforms() → uniformBlock() / stageHeader() /
 * samplerDeclarations() / assignVaryings()。
 *
 * @note 内部头：只给 wallpaper/common/ 下的实现文件用。
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <optional>

#include "wallpaper/common/shader/WeShaderTranslator.hpp"

namespace my_dock::wallpaper::scene::detail
{
/// @brief 写入失败原因。
inline void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

struct Declaration
{
    QByteArray qualifier;    ///< `uniform` / `varying` / `attribute`
    QByteArray type;         ///< 类型原文
    QByteArray name;         ///< 变量名
    qint32 arrayLength{0};   ///< 数组长度；0 表示不是数组
    QJsonObject annotation;  ///< 行尾注释里的 JSON 注解；没有为空
};
/**
 * @brief 一个阶段的扫描结果。
 */
struct StageScan
{
    QList<QByteArray> body;         ///< 去掉声明行与 `#extension` 行后的源码行
    QList<QByteArray> extensions;   ///< 源里的 `#extension` 行（已去首尾空白、按出现顺序去重）
    QList<Declaration> uniforms;    ///< 非采样器 uniform
    QList<Declaration> samplers;    ///< 采样器 uniform
    QList<Declaration> varyings;    ///< varying
    QList<Declaration> attributes;  ///< attribute
};
/**
 * @brief 合并后的 uniform（两个阶段的并集）。
 */
struct MergedUniform
{
    Declaration declaration;               ///< 声明（类型原文用于输出块声明）
    WeValueType type{WeValueType::Float};  ///< 值类型
};
/**
 * @brief 尝试把一行解析成声明。
 * @param line 一行源码（块注释已由 `detail::maskBlockComments()` 遮成空格，行注释保留）。
 * @param declaration 成功时写入声明。
 * @param malformed 以限定词开头却不符合单行单声明形式时置 true。
 * @return 是声明返回 true。
 */

bool parseDeclaration(const QByteArray& line, Declaration* declaration, bool* malformed);
bool scanStage(const QByteArray& source, const QString& stage, StageScan* out, QString* error);
std::optional<WeValueType> valueTypeOf(const QByteArray& type);
qint32 componentCount(WeValueType type);
qint32 baseSize(WeValueType type);
qint32 baseAlign(WeValueType type);
qint32 alignUp(qint32 value, qint32 align);
qint32 arrayStride(WeValueType type);
qint32 componentOffset(WeValueType type, qsizetype component);
QByteArray valueTypeName(WeValueType type);
std::optional<WeValueType> promoteValueType(WeValueType first, WeValueType second);
bool layoutUniforms(const StageScan& vertex, const StageScan& fragment,
                    QList<MergedUniform>* merged, QList<WeUniform>* result, qint32* totalBytes,
                    QString* error);
QByteArray uniformBlock(const QList<MergedUniform>& merged);
QByteArray stageHeader(const QList<QByteArray>& extensions, const QByteArray& defines,
                       const QByteArray& uniformBlockText);
qint32 samplerSlot(const QByteArray& name);
bool samplerDeclarations(const StageScan& scan, qint32* maxSlot, QByteArray* out, QString* error);
bool isVaryingType(const QByteArray& type);
bool assignVaryings(const StageScan& vertex, const StageScan& fragment, QList<Declaration>* order,
                    QString* error);
QByteArray attributeAssignment(const Declaration& declaration);
bool comboDefines(const QHash<QString, qint32>& combos, QByteArray* out, QString* error);
}  // namespace my_dock::wallpaper::scene::detail