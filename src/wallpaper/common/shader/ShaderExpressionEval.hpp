/**
 * @file   ShaderExpressionEval.hpp
 * @brief  着色器条件表达式的宏表与求值入口。
 *
 * @details 从 `ShaderPreprocessor.cpp` 拆出：`#if` 族指令的表达式求值（整数、`defined`、
 *          算术 / 比较 / 位 / 逻辑运算、括号与宏展开）自成一套，与「逐行筛选条件编译」的编排
 *          分开维护。内部记号、宏展开器与递归下降解析器都留在实现文件里，只暴露宏表与求值入口。
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QtGlobal>
#include <optional>

namespace my_dock::wallpaper::scene::shaderdetail
{
/**
 * @brief 一个宏定义。
 */
struct Macro
{
    QByteArray body;           ///< 宏体（已去注释、去首尾空白）
    bool functionLike{false};  ///< 是否是函数宏
};

/// 宏名 → 定义。
using MacroTable = QHash<QByteArray, Macro>;

/**
 * @brief 求值一条条件表达式。
 * @param text 表达式文本（已去注释）。
 * @param macros 当前宏表。
 * @param error 失败原因，可为 nullptr。
 * @return 值（0 为假）；语法错误、除零、展开过深时返回 nullopt。
 */
std::optional<qint64> evaluateCondition(const QByteArray& text, const MacroTable& macros,
                                        QString* error);
}  // namespace my_dock::wallpaper::scene::shaderdetail
