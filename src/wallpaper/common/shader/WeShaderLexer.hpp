/**
 * @file   WeShaderLexer.hpp
 * @brief  WE 着色器改写的词法工具：注释屏蔽、标识符判断 / 包含 / 替换、注解解析。
 *
 * @details
 * 从 `WeShaderTranslator.cpp` 拆出来的纯函数协作者：不持有状态，只处理 QByteArray 文本。
 * 注释屏蔽先于一切扫描，保证 `//` 与 `/* *\/` 里的标识符不会被误判；注解解析只认
 * `/*[COMBO] ... *\/` 形式的注释块。
 *
 * @note 内部头：只给 `wallpaper/common/` 下的实现文件用。
 */
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QtGlobal>

namespace my_dock::wallpaper::scene::detail
{
/// @brief 是否可作为标识符一部分的字符（字母、数字、下划线）。
bool isIdentChar(char ch);

/// @brief 文本是否是一个合法标识符（非空、首字符非数字）。
bool isIdentifier(const QByteArray& text);

/// @brief 屏蔽一行里的块注释片段，并维护跨行的块注释状态。
QByteArray maskBlockComments(const QByteArray& line, bool* inBlock);

/// @brief 把整份源码里的注释替换成空格（保留换行与长度，便于按行列报错）。
QByteArray maskComments(const QByteArray& source);

/// @brief 源码里是否出现该标识符（按完整标识符匹配，不匹配子串）。
bool containsIdentifier(const QByteArray& source, const QByteArray& name);

/// @brief 把源码里的完整标识符 from 替换成 to。
QByteArray replaceIdentifier(const QByteArray& source, const QByteArray& from,
                             const QByteArray& to);

/**
 * @brief 把与 GLSL 450 关键字 / 保留字同名的标识符改名为 `mydock_<原名>`。
 * @param source 源码（`#include` 已展开）。
 * @return 改名后的源码；注释与字符串内容原样保留，没有冲突时返回原字节。
 * @note WE 的着色器是旧式 GLSL，允许把 `sample`、`filter` 这类后来成为关键字的词当
 *       变量名（内置的 pulse 效果就写了 `vec4 sample = ...`）。生成 GLSL 450 后
 *       glslang 会把它们当关键字，必须在保留字与标识符冲突处统一改名；
 *       新名字若与源码里已有的标识符重名，追加下划线直到不冲突。
 */
QByteArray renameReservedIdentifiers(const QByteArray& source);

/**
 * @brief 解析 `/*[COMBO] {...} *\/` 形式的注解。
 * @param comment 注释内容（不含 `/*` 与 `*\/`）。
 * @return 解析出的 JSON 对象；不是注解或 JSON 无效时返回空对象。
 */
QJsonObject parseAnnotation(const QByteArray& comment);
}  // namespace my_dock::wallpaper::scene::detail
