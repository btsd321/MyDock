/**
 * @file   HeaderSelfContainment.cpp
 * @brief  只包含 `ClockWidget.hpp` 的编译单元：保证该头文件自包含。
 *
 * @details
 * `ClockWidget` 的成员用到了 `WidgetTimerId`（定义在 `widgets/WidgetContext.hpp`），
 * 头文件必须自己包含它，不能依赖 `.cpp` 或用例的 include 顺序。这个空翻译单元的
 * 唯一作用就是把「单独包含本头文件能否编过」变成编译期断言：一旦有人从
 * `ClockWidget.hpp` 里删掉必要的 include，本目标会立刻编译失败。
 *
 * @note 本文件不定义任何符号，只用来做包含检查，不要往这里加实现。
 */
#include "widgets/items/ClockWidget.hpp"
