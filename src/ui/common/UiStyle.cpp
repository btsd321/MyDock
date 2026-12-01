/**
 * @file   UiStyle.cpp
 * @brief  窗口美化令牌的派生实现（见头文件说明）。
 */
#include <QColor>

#include "render/Skin.hpp"
#include "ui/common/UiStyle.hpp"

namespace my_dock::ui
{
namespace
{
/// 皮肤色缺失时的中性深色兜底：窗口 / 卡片 / 文字 / 次要文字 / 强调色。
QColor fallbackWindow()
{
    return QColor(11, 16, 24);
}

QColor fallbackCard()
{
    return QColor(19, 28, 41);
}

QColor fallbackText()
{
    return QColor(232, 237, 245);
}

QColor fallbackTextDim()
{
    return QColor(154, 167, 184);
}

QColor fallbackAccent()
{
    return QColor(88, 200, 232);
}

/// 皮肤值有效才用，否则退回兜底色。
QColor pick(const QColor& value, const QColor& fallback)
{
    return value.isValid() ? value : fallback;
}
}  // namespace

QColor mixColor(const QColor& from, const QColor& to, qreal ratio)
{
    const qreal clamped = qBound(0.0, ratio, 1.0);
    const qreal inverse = 1.0 - clamped;
    return QColor(qRound(from.red() * inverse + to.red() * clamped),
                  qRound(from.green() * inverse + to.green() * clamped),
                  qRound(from.blue() * inverse + to.blue() * clamped),
                  qRound(from.alpha() * inverse + to.alpha() * clamped));
}

bool isLightColor(const QColor& color)
{
    const qreal luminance = (0.299 * color.redF() + 0.587 * color.greenF() + 0.114 * color.blueF());
    return luminance > 0.55;
}

UiStyle uiStyleFromSkin(const render::SkinSpec& skin)
{
    UiStyle style;
    const qint32 opacity = skin.opacity;

    style.window =
        render::blendedOpacity(pick(skin.colors.panelBackground, fallbackWindow()), opacity);
    style.border = render::blendedOpacity(
        pick(skin.colors.panelBorder.isValid() ? skin.colors.panelBorder : skin.colors.border,
             QColor(255, 255, 255, 26)),
        opacity);
    style.text = render::blendedOpacity(pick(skin.colors.text, fallbackText()), opacity);
    style.textDim = render::blendedOpacity(pick(skin.colors.textDim, fallbackTextDim()), opacity);
    style.accent = render::blendedOpacity(
        pick(skin.colors.selection.isValid() ? skin.colors.selection : fallbackAccent(),
             fallbackAccent()),
        opacity);

    // 卡片与输入底由窗口底向文字色混合得到：深色皮肤提亮、浅色皮肤压暗，
    // 两档固定比例保证层级差在小尺寸下也看得出来
    const QColor base = style.window;
    const qreal cardRatio = isLightColor(base) ? 0.05 : 0.07;
    const qreal hoverRatio = isLightColor(base) ? 0.10 : 0.13;
    style.card = mixColor(base, style.text, cardRatio);
    style.cardHover = mixColor(base, style.text, hoverRatio);
    return style;
}

/**
 * @brief 标题文字样式表：颜色 + 字号 + 半粗字重。
 * @param color 文字色。
 * @param pixelSize 字号（逻辑像素）。
 * @return Qt 样式表片段。
 * @note 颜色用 `QColor::name()`（丢弃 Alpha，与同组件的说明文字一致）：标题保持不透明，
 *       不随皮肤透明度淡出；要让整块面板一起淡出是另一个视觉决定，需成组调整。
 */
QString titleStyleSheet(const QColor& color, qint32 pixelSize)
{
    return QStringLiteral("color: %1; font-size: %2px; font-weight: 600;")
        .arg(color.name())
        .arg(pixelSize);
}
}  // namespace my_dock::ui
