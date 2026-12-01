/**
 * @file   MenuTheme.hpp
 * @brief  右键菜单的皮肤化样式：由当前 SkinSpec 生成 QMenu 样式表与统一图标尺寸。
 *
 * @details
 * 菜单是独立弹出窗口，不参与 dock 的三段式背景绘制，但它和 dock 同屏出现，配色必须
 * 与当前皮肤一致，否则浅色皮肤下会出现「dock 浅、菜单深」的割裂。这里做四件事：
 * - 把皮肤的面板色 / 边框色 / 文字色 / 悬停色 / 分隔线色按同一口径（`blendedOpacity`）
 *   折算成 QSS 颜色串；
 * - 给出统一的菜单图标边长与最小宽度，避免每个调用点各写一份常量；
 * - 暴露菜单文字色，供 `MenuActionIcons` 给 SVG 图标染色（内置是黑色描边，
 *   深色面板上必须染色才看得见）；
 * - 给菜单套上「无边框 + 分层窗口」外壳：样式表里的圆角与 alpha 只有在这种窗口上
 *   才生效，否则 Windows 会用窗口底色填满圆角、alpha 不参与合成。
 *
 * @note 本文件只用 QtCore + QtGui（颜色、字符串）的数据类型：样式表是纯字符串，
 *       可以在无 GUI 的用例里断言颜色与字号，符合「render 层可无 GUI 单测」的约定。
 *       唯一的窗口级接口 `applyMenuChrome()` 只接收前置声明的 `QMenu&`，实现放在 .cpp。
 * @note 依赖方向：本文件属于 ui 层，但只依赖 render 的数据结构，不反向依赖 DockWindow。
 */
#pragma once

#include <QColor>
#include <QString>
#include <QtGlobal>

/// @brief 前置声明：只传引用，窗口属性在 MenuTheme.cpp 里设置。
class QMenu;

namespace my_dock::render
{
struct SkinSpec;
}  // namespace my_dock::render

namespace my_dock::ui
{
/**
 * @brief 菜单图标边长（逻辑像素）。
 * @return 固定的 16；Qt 会按设备像素比取到 24 / 32 的实际位图。
 */
qint32 menuIconSize();

/**
 * @brief 菜单最小宽度（逻辑像素）。
 * @return 固定的 208，短文案时用它兜底，避免菜单过窄导致图标与文字挤压。
 */
qint32 menuMinimumWidth();

/**
 * @brief 给弹出菜单套上「无边框 + 分层窗口」外壳。
 * @param menu 任意层级的菜单：`exec()` 打开的主菜单与它的每个子菜单都要调用。
 * @note 圆角与半透明面板要求顶层窗口无边框且参与 alpha 合成：不设这两个属性时
 *       Windows 会用窗口底色填满圆角、alpha 也不参与合成（样式表本身没错，是宿主
 *       窗口没配好）。
 * @note 子菜单是独立 popup 顶层窗口，不继承父菜单的窗口属性，必须逐个调用。
 */
void applyMenuChrome(QMenu& menu);

/**
 * @brief 菜单主文字色（已按皮肤透明度折算）。
 * @param skin 当前生效的皮肤。
 * @return 一定有效的颜色；皮肤没配文字色时返回中性浅色。
 * @note 给 `MenuActionIcons::menuIcon()` 当染色参数：内置图标的 `currentColor`
 *       Qt 不解析，不染色就是黑色描边，在深色面板上不可见。
 */
QColor menuTextColor(const render::SkinSpec& skin);

/**
 * @brief 弹出面板的强调色（已按皮肤透明度折算）。
 * @param skin 当前生效的皮肤。
 * @return 一定有效的强调色；皮肤 `selection` 饱和度过低时退回中性蓝。
 * @note 供设置面板的来源卡片描边、焦点框等使用，避免在对话框里另算一套颜色。
 */
QColor panelAccentColor(const render::SkinSpec& skin);

/**
 * @brief 弹出面板的控件底色（已按皮肤透明度折算）。
 * @param skin 当前生效的皮肤。
 * @return 一定有效的底色。
 */
QColor panelSurfaceColor(const render::SkinSpec& skin);

/**
 * @brief 弹出面板的控件悬停底色（已按皮肤透明度折算）。
 * @param skin 当前生效的皮肤。
 * @return 一定有效的悬停色。
 */
QColor panelSurfaceHoverColor(const render::SkinSpec& skin);

/**
 * @brief 弹出面板的次要文字色（已按皮肤透明度折算）。
 * @param skin 当前生效的皮肤。
 * @return 一定有效的次要文字色。
 */
QColor panelTextDimColor(const render::SkinSpec& skin);

/**
 * @brief 由皮肤生成右键菜单样式表。
 *
 * @param skin 当前生效的皮肤。
 * @return 可直接交给 `QMenu::setStyleSheet()` 的样式表。
 *
 * @note 颜色取值与回退：
 *       - 面板背景 `colors.panelBackground`，Alpha 乘 `skin.opacity`；
 *       - 边框 `colors.panelBorder`，缺失时退回 `colors.border`；
 *       - 文字 `colors.text`、次要文字 `colors.textDim`、悬停 `colors.hover`、
 *         分隔线 `colors.separator`，全部同样乘 `skin.opacity`；
 *       - 无效色（未加载皮肤）统一给一组中性深色兜底，保证菜单在任何情况下都可读。
 * @note 子菜单箭头与勾选标记**不用图片**：交给 Qt 用当前调色板绘制，换肤后自动跟随
 *       文字色；用 `image:url(...svg)` 会得到一张不染色的黑色图标，深色皮肤下看不见。
 */
QString menuStyleSheet(const render::SkinSpec& skin);

/**
 * @brief 弹出面板里滚动条的粗细（逻辑像素）。
 * @return 固定的 8：滚动条区域只占 8px，滑块是 8px 宽的圆角条。
 * @note 样式表与用例都从这里取值，避免「样式表写 8、用例断言别的数」两处漂移；
 *       改这个值等于改观感，取值区间按设计约定保持在 8–10px。
 */
qint32 panelScrollBarExtent();

/**
 * @brief 由皮肤生成弹出面板 / 对话框的样式表（图标设置等对话框共用）。
 *
 * @param skin 当前生效的皮肤。
 * @return 可直接交给 `QDialog` 或 `QFrame#panel` 的样式表；覆盖 `QFrame#panel`、
 *         `QLabel`、`QLineEdit`、`QPushButton`、`QCheckBox`、`QComboBox`、`QSpinBox`
 *         （含 `::up-button` / `::down-button` / `::up-arrow` / `::down-arrow`）、
 *         `QScrollBar`（纵向 / 横向）与 `QSlider` 的默认 / 悬停 / 按下三态。
 *
 * @note 与 `menuStyleSheet()` 共用同一套取色与兜底规则（内部同一个 `derive()`），
 *       保证菜单和对话框不会「一个深一个浅」。
 * @note 数字框与滚动条的**子控件几何**必须写全：只给 `QSpinBox` 设 padding 时，
 *       Qt 仍按原生样式推算上下按钮矩形，上调按钮会落到点不到的位置；滚动条不写
 *       `QScrollBar` 规则则退回系统默认样式（深色面板上一块浅色控件）。
 * @note 面板背景画在 `QFrame#panel` 上，`QDialog` 本身保持透明：这样控件底色可以
 *       用带 Alpha 的叠加色，也不会影响 `QMessageBox` 等临时弹窗。
 */
QString panelStyleSheet(const render::SkinSpec& skin);
}  // namespace my_dock::ui
