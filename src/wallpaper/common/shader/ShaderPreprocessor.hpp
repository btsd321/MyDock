/**
 * @file   ShaderPreprocessor.hpp
 * @brief  着色器条件编译求值：按宏取值展开 `#if` / `#ifdef` / `#elif` / `#else` / `#endif`。
 *
 * @details
 * Wallpaper Engine 的着色器用 combo 宏切换代码分支，同一个 uniform 名在不同分支里可能是
 * 不同类型。翻译成 GLSL 450 之前先在 CPU 侧求出生效的分支，后续的声明扫描只看生效的代码：
 * - 条件表达式支持整数字面量、`defined`、算术 / 比较 / 位 / 逻辑运算与括号；
 * - 未定义的标识符按 0 处理（与 C 预处理器一致）；
 * - `#define` / `#undef` 在生效分支里照常记账并原样保留，交给后端编译器展开代码里的宏；
 * - 不生效的行与条件指令行输出为空行，行号与原文一致。
 *
 * @note 纯 CPU 逻辑，只依赖 QtCore。输入来自不可信的创意工坊内容，嵌套深度有上限。
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QtGlobal>
#include <optional>

namespace my_dock::wallpaper::scene
{
/// 条件指令允许的最大嵌套深度。
inline constexpr qint32 kMaxConditionalDepth = 64;

/**
 * @brief 求值源码里的条件编译指令，只保留生效的行。
 * @param source 已展开 #include 的源码。
 * @param defines 预先定义的整数宏（combo 取值等）。
 * @param error 失败原因，可为 nullptr。
 * @return 处理后的源码；指令不成对、嵌套超过 `kMaxConditionalDepth`、表达式语法错误、
 *         除以零、宏展开超过深度上限、条件里出现函数宏或表达式记号超过上限时返回 nullopt。
 */
std::optional<QByteArray> preprocessConditionals(const QByteArray& source,
                                                 const QHash<QString, qint32>& defines,
                                                 QString* error);
}  // namespace my_dock::wallpaper::scene
