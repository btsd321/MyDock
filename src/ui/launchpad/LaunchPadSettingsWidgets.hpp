/**
 * @file   LaunchPadSettingsWidgets.hpp
 * @brief  启动台设置面板的控件工厂：统一样式的按钮、缩略图、色块与「标签 + 控件」行。
 *
 * @details
 * 面板由背景段与网格 / 图标段组成，两段都要建同样的行卡片、缩略图与读数标签。
 * 这些工厂与尺寸常量收在一个内部头里（header-only，inline），让各段实现文件共用同一套
 * 视觉刻度；尺寸值仍是「面板内边距 / 行卡片内边距 / 滑杆宽度」那几档。
 *
 * @note 内部头：只允许 `src/ui/launchpad/` 下的实现文件包含。
 */
#pragma once

#include <QColor>
#include <QFrame>
#include <QHBoxLayout>
#include <QImage>
#include <QImageReader>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QSize>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <QtGlobal>

namespace my_dock::ui::detail
{
/// 「浏览…」/「选择…」按钮宽度：与右边缘对齐。
inline constexpr qint32 kBrowseButtonWidth = 64;
/// 背景来源详情卡的最小高度：四个页面切换时面板高度不跳。
inline constexpr qint32 kBackgroundCardHeight = 64;
/// 缩略图 / 色块的边长。
inline constexpr qint32 kThumbSide = 44;
/// 纯色十六进制输入框与「选择…」按钮的宽度。
inline constexpr qint32 kColorEditWidth = 92;
inline constexpr qint32 kColorButtonWidth = 64;
/// 行卡片的内边距：与 DockSettingsDialog 的 #row 卡片保持一致。
inline constexpr qint32 kRowHMargin = 12;
inline constexpr qint32 kRowVMargin = 8;
/// 段标题上方的额外间距。
inline constexpr qint32 kSectionSpacing = 6;
/// 滑杆固定宽度：0..100 的行程太窄不好拖，也太宽会把标签挤掉。
inline constexpr qint32 kSliderWidth = 150;
/// 百分比读数的宽度：三位数 + `%` 固定住，拖动时标签不会左右跳动。
inline constexpr qint32 kPercentLabelWidth = 40;

/**
 * @brief 建一个统一样式的按钮。
 * @param parent 父窗口。
 * @param text 按钮文字。
 * @param objectName 供 QSS 与用例定位的对象名。
 * @return 按钮指针。
 * @note 统一关掉 autoDefault：QDialog 里焦点在别的按钮上按回车会误触，只有「关闭」重开。
 */
inline QPushButton* makeButton(QWidget* parent, const QString& text, const QString& objectName)
{
    auto* button = new QPushButton(text, parent);
    button->setObjectName(objectName);
    button->setCursor(Qt::PointingHandCursor);
    button->setAutoDefault(false);
    return button;
}

/**
 * @brief 生成圆角缩略图（只按目标尺寸解码，不整图解码）。
 * @param path 图片路径；空路径返回空位图。
 * @param side 逻辑边长。
 * @param devicePixelRatio 目标像素比。
 * @return 已裁成正方形、带圆角与像素比的位图；读取 / 解码失败返回空位图。
 */
inline QPixmap roundedThumbnail(const QString& path, qint32 side, qreal devicePixelRatio)
{
    if (path.isEmpty())
    {
        return {};
    }
    const qreal dpr = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    const qint32 pixelSide = qMax<qint32>(1, qRound(static_cast<qreal>(side) * dpr));
    const QSize targetPx(pixelSide, pixelSide);

    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize sourceSize = reader.size();
    if (sourceSize.isValid() && !sourceSize.isEmpty())
    {
        // 按「铺满目标方框」的尺寸解码，再由下面的裁剪取中心，避免整张 4K 壁纸进内存
        reader.setScaledSize(sourceSize.scaled(targetPx, Qt::KeepAspectRatioByExpanding));
    }
    QImage image = reader.read();
    if (image.isNull())
    {
        return {};
    }
    image = image.scaled(targetPx, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    if (image.width() < targetPx.width() || image.height() < targetPx.height())
    {
        return {};
    }
    const QPoint offset((image.width() - targetPx.width()) / 2,
                        (image.height() - targetPx.height()) / 2);
    image = image.copy(QRect(offset, targetPx));

    QPixmap rounded(targetPx);
    rounded.fill(Qt::transparent);
    QPainter painter(&rounded);
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath clip;
    const qreal radius = 8.0 * dpr;
    clip.addRoundedRect(
        QRectF(0.0, 0.0, static_cast<qreal>(pixelSide), static_cast<qreal>(pixelSide)), radius,
        radius);
    painter.setClipPath(clip);
    painter.drawImage(0, 0, image);
    painter.end();
    rounded.setDevicePixelRatio(dpr);
    return rounded;
}

/**
 * @brief 建一个固定边长、居中显示的缩略图标签。
 * @param parent 父窗口。
 * @param objectName 供 QSS 与用例定位的对象名。
 * @return 标签指针。
 */
inline QLabel* makeThumbLabel(QWidget* parent, const QString& objectName)
{
    auto* label = new QLabel(parent);
    label->setObjectName(objectName);
    label->setFixedSize(kThumbSide, kThumbSide);
    label->setAlignment(Qt::AlignCenter);
    return label;
}

/**
 * @brief 把缩略图写进标签；路径不可用时显示占位文字。
 * @param label 目标标签。
 * @param path 图片路径。
 * @param fallback 读取失败时的占位文字。
 * @param devicePixelRatio 目标像素比。
 */
inline void applyThumbnail(QLabel* label, const QString& path, const QString& fallback,
                           qreal devicePixelRatio)
{
    const QPixmap thumbnail = roundedThumbnail(path, kThumbSide, devicePixelRatio);
    if (thumbnail.isNull())
    {
        label->setPixmap(QPixmap());
        label->setText(fallback);
        return;
    }
    label->setText(QString());
    label->setPixmap(thumbnail);
}

/**
 * @brief 由颜色生成色块的内联样式。
 * @param color 色块颜色。
 * @param border 边框颜色。
 * @return 可直接交给 `setStyleSheet()` 的样式。
 */
inline QString swatchStyle(const QColor& color, const QColor& border)
{
    return QStringLiteral("background-color:%1;border:1px solid %2;border-radius:8px;")
        .arg(color.name(QColor::HexRgb), border.name(QColor::HexRgb));
}

/**
 * @brief 向页面追加一个段标题。
 * @param layout 目标布局。
 * @param text 标题文字。
 */
inline void addSectionTitle(QVBoxLayout* layout, const QString& text)
{
    auto* title = new QLabel(text, layout->parentWidget());
    title->setObjectName(QStringLiteral("sectionTitle"));
    layout->addSpacing(kSectionSpacing);
    layout->addWidget(title);
}

/**
 * @brief 向页面追加一行「标签 + 控件 [+ 尾部控件]」卡片。
 * @param layout 目标布局。
 * @param label 左侧标签；为空时占位伸展。
 * @param control 右侧控件。
 * @param trailing 尾部控件（例如百分比读数），可为 nullptr。
 * @return 新建的行卡片。
 */
inline QFrame* addSettingRow(QVBoxLayout* layout, const QString& label, QWidget* control,
                             QWidget* trailing = nullptr)
{
    QWidget* panel = layout->parentWidget();
    auto* row = new QFrame(panel);
    row->setObjectName(QStringLiteral("row"));
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(kRowHMargin, kRowVMargin, kRowHMargin, kRowVMargin);
    rowLayout->setSpacing(8);
    if (label.isEmpty())
    {
        rowLayout->addStretch(1);
    }
    else
    {
        rowLayout->addWidget(new QLabel(label, row), 1);
    }
    if (trailing != nullptr)
    {
        rowLayout->addWidget(trailing, 0);
    }
    rowLayout->addWidget(control, 0);
    layout->addWidget(row);
    return row;
}
}  // namespace my_dock::ui::detail
