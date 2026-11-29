/**
 * @file   WidgetItemStyle.hpp
 * @brief  内置小部件共用的绘制辅助：字号自适应、文字降透明度与配色混合（纯函数）。
 *
 * @details
 * 时钟 / 日历 / 电池三种小部件的共同问题：内容区尺寸随缩放档位（50–200%）变化，
 * 字号必须跟着变；同时必须在皮肤给的配色上派生「次要文字」「高亮底色」「电量条填充」
 * 三种色阶。这些换算都不碰窗口与硬件，集中在本文件里让三个小部件共用同一套口径，
 * 用例也可以直接断言（不需要构造窗口）。
 *
 * @note
 * - 只依赖 QtGui（`QFont` / `QFontMetricsF` / `QColor`），不依赖 QWidget、不做 IO。
 * - `fitTextToBox()` 内部逐像素试字号并构造 `QFontMetricsF`，属于「重建缓存」级别的开销：
 *   只在 `applySettings()` / 尺寸变化这些绘制路径之外调用。
 * - 颜色派生一律保留传入色的 Alpha：小部件拿到的皮肤色已经由 `WidgetWindow` 按
 *   `opacity` 折算过，这里再动 Alpha 就成了第二套口径（见 AGENTS.md 的皮肤陷阱）。
 *
 * @warning 绘制路径（`paintContent()`）里只允许读取本文件算好的缓存结果，
 *          不要逐帧调用 `fitTextToBox()`。
 */

#pragma once

#include <QColor>
#include <QFont>
#include <QFontMetricsF>
#include <QString>
#include <QtGlobal>
#include <QtMath>

namespace my_dock::widgets
{
/// 字号自适应的保底字号（像素）：再小就不可读，宁可轻微溢出。
inline constexpr qint32 kMinFittedPixelSize = 8;

/// 次要文字相对主文字的 Alpha 系数（时间/日期行、状态行、非本月日期）。
inline constexpr qreal kSecondaryTextAlpha = 0.70;

/// 更弱的文字 Alpha 系数（非本月日期、星期头这类几乎只是背景信息的文字）。
inline constexpr qreal kTertiaryTextAlpha = 0.45;

/**
 * @brief 字号自适应结果：字体与在给定样本串上的度量。
 */
struct FittedText
{
    QFont font;          ///< 按预算设置好的字体（含像素字号与粗细）
    qreal width{0.0};    ///< 样本串在该字体下的宽度（像素）
    qreal ascent{0.0};   ///< 字体 ascent（像素）
    qreal descent{0.0};  ///< 字体 descent（像素）
    qreal height{0.0};   ///< 行高 ascent + descent（像素）
};

/**
 * @brief 在宽高预算内选一个尽量大的像素字号，并返回该字号下的度量。
 * @param base 原型字体（通常传 `QWidget::font()`，保留系统字体族与抗锯齿设置）。
 * @param sample 用于测量的样本串，应当是该行「最宽的可见文本」（如 `88:88:88`）。
 * @param maxPixelSize 字号上限（像素），由调用方按内容区高度给出。
 * @param maxWidth 可用宽度（像素）；样本串宽度超过它时继续缩小字号。
 * @param maxHeight 可用高度（像素）；行高超过它时继续缩小字号。
 * @param bold true 表示加粗（日历的「今天」、电池的百分比用它突出）。
 * @return 选中的字体与度量；预算内连保底字号都放不下时返回保底字号（调用方允许轻微溢出）。
 * @note 纯函数，只读输入；不缓存结果，调用方自己把返回的 `FittedText` 存成成员。
 */
inline FittedText fitTextToBox(const QFont& base, const QString& sample, qint32 maxPixelSize,
                               qreal maxWidth, qreal maxHeight, bool bold = false)
{
    const qint32 startPixelSize = qMax(kMinFittedPixelSize, maxPixelSize);
    // 从预算字号往下试：窗口越小字号越小，取第一个宽高都放得下的字号
    for (qint32 pixelSize = startPixelSize; pixelSize >= kMinFittedPixelSize; --pixelSize)
    {
        QFont font = base;
        font.setPixelSize(pixelSize);
        font.setBold(bold);
        const QFontMetricsF metrics(font);
        const qreal width = metrics.horizontalAdvance(sample);
        if (width <= maxWidth && metrics.height() <= maxHeight)
        {
            return FittedText{font, width, metrics.ascent(), metrics.descent(), metrics.height()};
        }
    }

    // 预算内放不下（内容区极小或文本极长）：退回保底字号，让调用方按原样绘制
    QFont font = base;
    font.setPixelSize(kMinFittedPixelSize);
    font.setBold(bold);
    const QFontMetricsF metrics(font);
    return FittedText{font, metrics.horizontalAdvance(sample), metrics.ascent(), metrics.descent(),
                      metrics.height()};
}

/**
 * @brief 把颜色按比例降低 Alpha，得到「次要文字」色阶。
 * @param color 已按皮肤透明度折算过的颜色（无效色原样返回）。
 * @param factor Alpha 系数，1.0 表示不降。
 * @return 降过 Alpha 的颜色；返回值仍是同一种色相，只是更淡。
 */
inline QColor dimmedColor(const QColor& color, qreal factor)
{
    if (!color.isValid())
    {
        return color;
    }
    QColor result = color;
    result.setAlphaF(qBound<qreal>(0.0, color.alphaF() * factor, 1.0));
    return result;
}

/**
 * @brief 按比例把强调色混进底色，Alpha 沿用底色（保持皮肤透明度口径）。
 * @param base 底色（通常是皮肤折算后的主文字色）。
 * @param accent 强调色（电量警示这类语义色，不是皮肤色）。
 * @param accentRatio 强调色所占比例 0–1。
 * @return 混合后的颜色；任一输入无效时返回另一个。
 * @note 用来把「固定的语义色」拉进皮肤色系，避免在小部件里硬编码皮肤配色。
 */
inline QColor mixedColor(const QColor& base, const QColor& accent, qreal accentRatio)
{
    if (!base.isValid())
    {
        return accent;
    }
    if (!accent.isValid())
    {
        return base;
    }
    const qreal ratio = qBound<qreal>(0.0, accentRatio, 1.0);
    const qreal inverse = 1.0 - ratio;
    QColor result(qRound(base.red() * inverse + accent.red() * ratio),
                  qRound(base.green() * inverse + accent.green() * ratio),
                  qRound(base.blue() * inverse + accent.blue() * ratio));
    // 透明度沿用底色：底色已经按皮肤 opacity 折算过，再叠一次会变成两套口径
    result.setAlphaF(base.alphaF());
    return result;
}
}  // namespace my_dock::widgets
