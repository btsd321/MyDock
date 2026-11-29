/**
 * @file   UiStyle.hpp
 * @brief  窗口美化的设计令牌：由当前皮肤派生的表面 / 文字 / 强调色与圆角、间距。
 *
 * @details
 * 对话框与面板不参与 dock 的三段式背景绘制，但必须和 dock 同屏协调。这里把
 * `SkinSpec` 折算成一组语义化令牌（surface 0/1/2、border、text、textDim、accent），
 * 再叠加固定的圆角 / 间距 / 字号刻度，供 `PageHeader`、`SettingCard`、
 * `SegmentedControl`、`EmptyState` 共用。
 *
 * @note 颜色一律走 `render::blendedOpacity()`，与 `MenuTheme` 同一口径：换肤或改
 *       透明度时，菜单与对话框不会出现「一个变透、一个不变」。
 * @note 本文件只依赖 QtCore + QtGui 与 render 的数据结构，可在无 GUI 的用例里断言令牌。
 */
#pragma once

#include <QColor>
#include <QString>
#include <QtGlobal>

namespace my_dock::render
{
struct SkinSpec;
}

namespace my_dock::ui
{
/// 视觉令牌：由皮肤派生，组件只认这套语义名，不直接读 SkinSpec。
struct UiStyle
{
    QColor window;     ///< 窗口底（surface 0）
    QColor card;       ///< 卡片 / 分组底（surface 1）
    QColor cardHover;  ///< 输入框 / 悬停底（surface 2）
    QColor border;     ///< 分隔线与卡片描边
    QColor text;       ///< 主文字
    QColor textDim;    ///< 次要文字
    QColor accent;     ///< 强调色（选中、焦点环、主按钮）

    qint32 radiusWindow = 14;  ///< 窗口圆角
    qint32 radiusCard = 10;    ///< 卡片圆角
    qint32 radiusControl = 8;  ///< 控件圆角

    qint32 space1 = 4;   ///< 最小间距
    qint32 space2 = 8;   ///< 控件内间距
    qint32 space3 = 12;  ///< 卡片内边距
    qint32 space4 = 16;  ///< 卡片间距
    qint32 space5 = 24;  ///< 页边距

    qint32 titleSize = 20;    ///< 页面标题字号（SemiBold）
    qint32 sectionSize = 15;  ///< 分组标题字号（SemiBold）
    qint32 bodySize = 13;     ///< 正文字号
    qint32 captionSize = 12;  ///< 辅助文字字号
};

/**
 * @brief 由当前皮肤派生一套窗口令牌。
 * @param skin 当前生效的皮肤。
 * @return 一定有效的令牌；皮肤色缺失时退回中性深色，保证任何皮肤下都可读。
 */
UiStyle uiStyleFromSkin(const render::SkinSpec& skin);

/**
 * @brief 在两种颜色之间按比例混合。
 * @param from 起始色。
 * @param to 目标色。
 * @param ratio 目标色占比，0–1。
 * @return 混合后的颜色；Alpha 取 `from` 的 Alpha。
 */
QColor mixColor(const QColor& from, const QColor& to, qreal ratio);

/**
 * @brief 标题文字样式表：颜色 + 字号 + 半粗字重。
 * @param color 文字色。
 * @param pixelSize 字号（逻辑像素）。
 * @return 可直接交给 `QLabel::setStyleSheet()` 的文字样式，不含内边距与背景。
 * @note 字重固定 600（与 `QFont::DemiBold` 同值）：页面标题、分组标题与空状态标题
 *       共用一套，调用方不要再用 `setFont()` 重复设一遍字号与字重。
 * @note 颜色走 `render::cssColor()`，与 `MenuTheme` / `panelStyleSheet()` 同一口径：
 *       标题会和其他文字一起按皮肤透明度淡出，不会出现「正文变透、标题不透明」。
 */
QString titleStyleSheet(const QColor& color, qint32 pixelSize);

/**
 * @brief 判断颜色是否为浅色（用于决定卡片该提亮还是压暗）。
 * @param color 待判断颜色。
 * @return 相对亮度大于 0.55 时返回 true。
 */
bool isLightColor(const QColor& color);
}  // namespace my_dock::ui
