/**
 * @file   WeatherWidgetUi.cpp
 * @brief  天气小部件的界面实现：布局、格式化、图标缓存、paintContent 与用户可见兜底。
 *
 * @details
 * `WeatherWidget` 的实现按职责拆成两个编译单元（单文件 600 行上限，见 docs/cpp-typle.md）：
 * - `WeatherWidget.cpp`：生命周期、客户端启停、定位优先级链、快照状态与点击入口；
 * - 本文件：纯几何与格式化（布局、3 天分列、温度文本、图标资源路径）、图标位图缓存、
 *   `paintContent()`、「说明用途」的定位授权对话框，以及署名链接的打开动作。
 *
 * 拆分的另一个好处是绘制代码与网络 / 定位完全分离：本文件不碰 `QNetworkAccessManager`，
 * 也不在绘制路径里做 IO（`loadIcon()` 只在 `rebuildFromSnapshot()` 里调用）。
 *
 * @note 缺少 Qt SVG 插件时 `QPixmap` 加载失败，绘制退回 `drawWeatherGlyph()` 的自绘图形，
 *       小部件不会变成空白。
 *
 * @warning `paintContent()` 每帧调用：只贴缓存位图与预格式化字符串，禁止加载资源、
 *          禁止格式化字符串。
 */
#include <QColor>
#include <QDesktopServices>
#include <QFont>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QPushButton>
#include <QRect>
#include <QString>
#include <QStringView>
#include <QUrl>
#include <QtGlobal>
#include <QtMath>

#include "widgets/host/WeatherClient.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/WeatherWidget.hpp"
#include "widgets/items/WidgetItemStyle.hpp"

namespace my_dock::widgets
{
namespace
{
/**
 * @brief 图标资源目录前缀（与 `WidgetTypes.hpp` 里的类型图标一致）。
 * @return 资源路径前缀；按仓库约定用函数返回 `QStringLiteral`，不定义命名空间级 `QString` 常量。
 */
QString iconResourcePrefix()
{
    return QStringLiteral(":/icons/ui/");
}

/**
 * @brief 按缩放档位折算一个逻辑像素值。
 * @param logical 逻辑像素值（scale = 100）。
 * @param scalePercent 缩放档位（50–200）。
 * @return 折算后的像素值，至少 1。
 */
qint32 scaled(qint32 logical, qint32 scalePercent)
{
    const qint32 percent = qMax(scalePercent, kMinWidgetScale);
    return qMax(1, qRound(static_cast<qreal>(logical) * static_cast<qreal>(percent) / 100.0));
}

/**
 * @brief 判断图标名是否属于某个类别。
 * @param name 图标名。
 * @param needle 关键字，例如 `cloud`。
 * @return 包含该关键字返回 true。
 */
bool iconNameContains(const QString& name, QStringView needle)
{
    return name.contains(needle);
}

/**
 * @brief 自绘一个极简天气图形。
 *
 * @details
 * 契约要求用 `:/icons/ui/<iconName>.svg`。图标解码依赖 Qt SVG 插件与打包进去的 qrc 资源；
 * 两者缺失时 `QPixmap` 会加载失败，小部件就会变成空白。为此这里按类别画一个可辨认的
 * 替代图形（晴 / 月 / 云 / 雨 / 雪 / 雷 / 雾 / 未知）。
 * 图标可用时 `m_currentIcon` 非空，绘制走位图分支，本函数不参与。
 *
 * @param painter 画笔。
 * @param rect 目标矩形。
 * @param iconName 图标名。
 * @param color 线条与填充色（皮肤文字色）。
 * @warning 只做整数运算与基本图元，不加载资源、不创建字体。
 */
void drawWeatherGlyph(QPainter& painter, const QRect& rect, const QString& iconName,
                      const QColor& color)
{
    if (rect.isEmpty())
    {
        return;
    }
    painter.save();
    painter.setPen(QPen(color, qMax<qint32>(1, rect.width() / 16)));
    painter.setBrush(Qt::NoBrush);

    const QRectF box(rect);
    const qreal margin = box.width() / 8.0;
    const QRectF inner = box.adjusted(margin, margin, -margin, -margin);
    const QPointF center = inner.center();

    if (iconNameContains(iconName, QStringLiteral("sun")))
    {
        // 晴：实心圆 + 8 条射线
        const qreal radius = inner.width() / 4.0;
        painter.setBrush(color);
        painter.drawEllipse(center, radius, radius);
        painter.setBrush(Qt::NoBrush);
        for (qint32 step = 0; step < 8; ++step)
        {
            const qreal angle = static_cast<qreal>(step) * M_PI / 4.0;
            const QPointF from(center.x() + qCos(angle) * radius * 1.5,
                               center.y() + qSin(angle) * radius * 1.5);
            const QPointF to(center.x() + qCos(angle) * radius * 2.0,
                             center.y() + qSin(angle) * radius * 2.0);
            painter.drawLine(from, to);
        }
    }
    else if (iconNameContains(iconName, QStringLiteral("moon")))
    {
        // 月：两个椭圆按奇偶填充相减得到月牙
        QPainterPath path;
        path.setFillRule(Qt::OddEvenFill);
        path.addEllipse(inner.adjusted(0, 0, -inner.width() / 4.0, 0));
        path.addEllipse(inner.translated(inner.width() / 3.0, -inner.height() / 6.0));
        painter.setBrush(color);
        painter.setPen(Qt::NoPen);
        painter.drawPath(path);
    }
    else if (iconNameContains(iconName, QStringLiteral("haze")))
    {
        // 雾：三条错位的横线
        for (qint32 line = 0; line < 3; ++line)
        {
            const qreal y = inner.top() + inner.height() * (0.25 + 0.25 * line);
            const qreal left = inner.left() + (line == 1 ? inner.width() / 6.0 : 0.0);
            painter.drawLine(QPointF(left, y), QPointF(inner.right(), y));
        }
    }
    else
    {
        // 云（含雨 / 雪 / 雷 / 未知）：三个叠圆 + 底边，再按类别加降水符号
        painter.setBrush(color);
        painter.setPen(Qt::NoPen);
        const qreal baseY = inner.top() + inner.height() * 0.6;
        const qreal ballRadius = inner.width() / 5.0;
        painter.drawEllipse(QPointF(inner.left() + ballRadius * 1.2, baseY), ballRadius,
                            ballRadius);
        painter.drawEllipse(QPointF(center.x(), baseY - ballRadius * 0.5), ballRadius * 1.2,
                            ballRadius * 1.2);
        painter.drawEllipse(QPointF(inner.right() - ballRadius * 1.2, baseY), ballRadius,
                            ballRadius);
        painter.drawRoundedRect(QRectF(inner.left(), baseY, inner.width(), ballRadius * 1.4),
                                ballRadius / 2.0, ballRadius / 2.0);

        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(color, qMax<qint32>(1, rect.width() / 16)));
        const qreal dropTop = baseY + ballRadius * 1.8;
        if (iconNameContains(iconName, QStringLiteral("rain")))
        {
            for (qint32 drop = 0; drop < 3; ++drop)
            {
                const qreal x = inner.left() + inner.width() * (0.25 + 0.25 * drop);
                painter.drawLine(QPointF(x, dropTop), QPointF(x - inner.width() / 12.0,
                                                              dropTop + inner.height() * 0.15));
            }
        }
        else if (iconNameContains(iconName, QStringLiteral("snow")))
        {
            painter.setBrush(color);
            for (qint32 flake = 0; flake < 3; ++flake)
            {
                const QPointF point(inner.left() + inner.width() * (0.25 + 0.25 * flake), dropTop);
                painter.drawEllipse(point, rect.width() / 24.0, rect.width() / 24.0);
            }
        }
        else if (iconNameContains(iconName, QStringLiteral("storm")))
        {
            const QPointF top(center.x(), dropTop);
            painter.drawLine(
                top, QPointF(center.x() - inner.width() / 8.0, dropTop + inner.height() * 0.12));
            painter.drawLine(
                QPointF(center.x() - inner.width() / 8.0, dropTop + inner.height() * 0.12),
                QPointF(center.x() + inner.width() / 8.0, dropTop + inner.height() * 0.2));
        }
        else if (iconNameContains(iconName, QStringLiteral("question")))
        {
            // 未知：云下画一个问号（用画笔的三段折线，不依赖字体）
            const QPointF start(center.x() - rect.width() / 12.0, dropTop + rect.height() / 16.0);
            painter.drawLine(
                start, QPointF(start.x() + rect.width() / 6.0, start.y() + rect.height() / 16.0));
            painter.drawLine(
                QPointF(start.x() + rect.width() / 6.0, start.y() + rect.height() / 16.0),
                QPointF(center.x(), start.y() + rect.height() / 8.0));
            painter.drawLine(QPointF(center.x(), start.y() + rect.height() / 8.0),
                             QPointF(center.x(), start.y() + rect.height() / 5.0));
        }
    }
    painter.restore();
}
}  // namespace

QString weatherIconResourcePath(QStringView iconName)
{
    const QString name = iconName.isEmpty() ? weatherUnknownIconName() : iconName.toString();
    return iconResourcePrefix() + name + QStringLiteral(".svg");
}

QString formatTemperature(qreal celsius)
{
    if (!qIsFinite(celsius))
    {
        return QStringLiteral("--");
    }
    return QStringLiteral("%1°").arg(qRound(celsius));
}

QString formatTemperatureRange(qreal maxCelsius, qreal minCelsius)
{
    return QStringLiteral("%1/%2").arg(formatTemperature(maxCelsius),
                                       formatTemperature(minCelsius));
}

WeatherLayout computeWeatherLayout(const QRect& content, qint32 scalePercent)
{
    WeatherLayout layout;
    if (content.isEmpty())
    {
        return layout;
    }
    const qint32 line = scaled(kWeatherLineHeight, scalePercent);
    qint32 iconExtent = scaled(kWeatherIconSize, scalePercent);
    // 图标不要超过内容高度的三分之一，否则小尺寸下会把文本全挤掉
    iconExtent = qMin(iconExtent, qMax(line, content.height() / 3));
    const qint32 gap = scaled(8, scalePercent);

    layout.iconRect = QRect(content.left(), content.top(), iconExtent, iconExtent);
    const qint32 textLeft = layout.iconRect.right() + 1 + gap;
    const qint32 textWidth = qMax(0, content.right() - textLeft + 1);
    const qint32 temperatureHeight = iconExtent / 2;
    layout.temperatureRect = QRect(textLeft, content.top(), textWidth, temperatureHeight);
    layout.conditionRect = QRect(textLeft, content.top() + temperatureHeight, textWidth,
                                 iconExtent - temperatureHeight);
    layout.placeRect = QRect(content.left(), layout.iconRect.bottom() + 1, content.width(), line);
    layout.detailRect = QRect(content.left(), layout.placeRect.bottom() + 1, content.width(), line);
    // 署名固定贴在内容区底部（契约 §8：数据旁必须给出署名）
    layout.attributionRect =
        QRect(content.left(), content.bottom() - line + 1, content.width(), line);
    const qint32 forecastTop = layout.detailRect.bottom() + 1 + scaled(2, scalePercent);
    layout.forecastRect = QRect(content.left(), forecastTop, content.width(),
                                qMax(0, layout.attributionRect.top() - forecastTop));
    return layout;
}

QRect weatherForecastColumn(const QRect& forecastRect, qsizetype index, qsizetype count)
{
    if (count <= 0 || index < 0 || index >= count || forecastRect.isEmpty())
    {
        return QRect();
    }
    const qint32 left =
        forecastRect.left() + static_cast<qint32>(forecastRect.width() * index / count);
    const qint32 right =
        forecastRect.left() + static_cast<qint32>(forecastRect.width() * (index + 1) / count) - 1;
    return QRect(left, forecastRect.top(), qMax(0, right - left + 1), forecastRect.height());
}

void WeatherWidget::rebuildFromSnapshot()
{
    // 文字与图标都在绘制路径之外准备好，paintContent() 只贴缓存
    if (m_snapshot.valid)
    {
        m_temperatureText = formatTemperature(m_snapshot.temperatureC);
        m_conditionText = m_snapshot.condition;
        m_placeText = m_snapshot.place.isEmpty() ? tr("当前位置") : m_snapshot.place;
        m_detailText = tr("湿度 %1%   风速 %2 km/h")
                           .arg(qRound(m_snapshot.humidity))
                           .arg(qRound(m_snapshot.windKmh));
    }
    else
    {
        m_temperatureText.clear();
        m_conditionText = tr("天气不可用");
        m_placeText.clear();
        m_detailText.clear();
    }

    // 图标：当前天气 + 3 天预报，尺寸跟着缩放档位走
    const WeatherLayout layout = computeWeatherLayout(contentRect(), scalePercent());
    m_currentIcon = loadIcon(m_snapshot.iconName, layout.iconRect.width());
    if (m_currentIcon.isNull() && !m_iconWarningLogged)
    {
        m_iconWarningLogged = true;
        WidgetContext* source = context();
        if (source != nullptr)
        {
            source->log(WidgetLogLevel::Warning,
                        QStringLiteral("无法加载天气图标资源（需要 Qt SVG 插件），退回自绘图形：%1")
                            .arg(weatherIconResourcePath(m_snapshot.iconName)));
        }
    }

    m_forecastRows.clear();
    const QRect column = weatherForecastColumn(layout.forecastRect, 0, kWeatherForecastColumns);
    const qint32 forecastIconExtent = qMax(8, qMin(column.width(), column.height()) * 2 / 5);
    const qsizetype days = qMin<qsizetype>(m_snapshot.daily.size(), kWeatherForecastColumns);
    for (qsizetype index = 0; index < days; ++index)
    {
        const DailyForecast& day = m_snapshot.daily.at(index);
        WeatherForecastRow row;
        row.dateText = day.date.toString(QStringLiteral("MM/dd"));
        row.rangeText = formatTemperatureRange(day.temperatureMaxC, day.temperatureMinC);
        row.iconName = day.iconName;
        row.icon = loadIcon(day.iconName, forecastIconExtent);
        m_forecastRows.append(row);
    }
}

QPixmap WeatherWidget::loadIcon(QStringView iconName, qint32 extent) const
{
    if (extent <= 0)
    {
        return QPixmap();
    }
    const QPixmap source(weatherIconResourcePath(iconName));
    if (source.isNull())
    {
        return QPixmap();  // 资源缺失或没有 SVG 插件：交给自绘图形兜底
    }
    const qreal ratio = devicePixelRatioF();
    QPixmap target(QSize(extent, extent) * ratio);
    target.setDevicePixelRatio(ratio);
    target.fill(Qt::transparent);
    {
        QPainter painter(&target);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawPixmap(QRect(0, 0, extent, extent), source, source.rect());
        // 内置图标是黑色描边：用皮肤文字色染色，深色面板上才看得见
        const QColor tint =
            textColor().isValid() ? textColor() : palette().color(QPalette::WindowText);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(QRect(0, 0, extent, extent), tint);
    }
    return target;
}

void WeatherWidget::updateCachedStyle()
{
    const qint32 scalePercent = this->scalePercent();
    m_temperatureFont = font();
    m_temperatureFont.setPixelSize(qMax(10, scaled(26, scalePercent)));
    m_bodyFont = font();
    m_bodyFont.setPixelSize(qMax(8, scaled(13, scalePercent)));
    m_hintFont = font();
    m_hintFont.setPixelSize(qMax(8, scaled(10, scalePercent)));
    // 字体变了不影响快照文字，但图标边长要跟着档位重算
    rebuildFromSnapshot();
}

void WeatherWidget::showStatus(QStringView text)
{
    m_statusText = text.toString();
    WidgetContext* source = context();
    if (source == nullptr)
    {
        update();
        return;
    }
    if (m_statusTimer != 0)
    {
        source->clearTimer(m_statusTimer);
        m_statusTimer = 0;
    }
    if (!m_statusText.isEmpty())
    {
        m_statusTimer = source->setTimeout(kWeatherStatusVisibleMs,
                                           [this]()
                                           {
                                               m_statusTimer = 0;
                                               m_statusText.clear();
                                               update();
                                           });
    }
    update();
}

bool WeatherWidget::confirmLocationConsent()
{
    // 契约 §8 第 3 条要求「弹窗说明用途」；未打包的桌面程序不会有系统权限弹窗，
    // 所以用途说明必须由这里给出。
    QMessageBox box(QMessageBox::Question, tr("定位权限"), tr("是否允许使用定位来显示本地天气？"),
                    QMessageBox::NoButton, this);
    box.setInformativeText(
        tr("位置只用于向你显示本地天气，不会上传到我们的服务器；"
           "天气数据由 Open-Meteo 提供。"));
    QPushButton* allow = box.addButton(tr("允许"), QMessageBox::AcceptRole);
    box.addButton(tr("不允许"), QMessageBox::RejectRole);
    box.setDefaultButton(allow);
    box.exec();
    return box.clickedButton() == allow;
}

void WeatherWidget::openExternalUrl(const QUrl& url)
{
    QDesktopServices::openUrl(url);
}

void WeatherWidget::paintContent(QPainter& painter, const QRect& contentRect)
{
    if (contentRect.isEmpty())
    {
        return;
    }
    const WeatherLayout layout = computeWeatherLayout(contentRect, scalePercent());
    const QColor text = textColor().isValid() ? textColor() : palette().color(QPalette::WindowText);
    const QRect line = layout.detailRect;

    if (m_snapshot.valid)
    {
        if (!m_currentIcon.isNull())
        {
            painter.drawPixmap(layout.iconRect, m_currentIcon);
        }
        else
        {
            drawWeatherGlyph(painter, layout.iconRect, m_snapshot.iconName, text);
        }

        painter.setPen(text);
        painter.setFont(m_temperatureFont);
        painter.drawText(layout.temperatureRect,
                         Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, m_temperatureText);
        painter.setFont(m_bodyFont);
        painter.drawText(layout.conditionRect, Qt::AlignLeft | Qt::AlignTop | Qt::TextSingleLine,
                         m_conditionText);
        painter.setFont(m_hintFont);
        painter.drawText(layout.placeRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                         m_placeText);
        painter.setFont(m_bodyFont);
        painter.drawText(layout.detailRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                         m_detailText);

        // 3 天预报：日期 / 图标 / 最高最低
        for (qsizetype index = 0; index < m_forecastRows.size(); ++index)
        {
            const WeatherForecastRow& row = m_forecastRows.at(index);
            const QRect column =
                weatherForecastColumn(layout.forecastRect, index, kWeatherForecastColumns);
            if (column.isEmpty())
            {
                break;
            }
            const qint32 columnLine = qMax(1, column.height() / 3);
            const QRect dateRect(column.left(), column.top(), column.width(), columnLine);
            painter.setFont(m_hintFont);
            painter.drawText(dateRect, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine,
                             row.dateText);
            const qint32 iconExtent =
                qMax(8, qMin(column.width(), column.height() - 2 * columnLine));
            const QRect iconRect(column.center().x() - iconExtent / 2, dateRect.bottom() + 1,
                                 iconExtent, iconExtent);
            if (!row.icon.isNull())
            {
                painter.drawPixmap(iconRect, row.icon);
            }
            else
            {
                drawWeatherGlyph(painter, iconRect, row.iconName, text);
            }
            painter.setFont(m_hintFont);
            painter.setPen(text);
            painter.drawText(QRect(column.left(), iconRect.bottom() + 1, column.width(),
                                   qMax(0, column.bottom() - iconRect.bottom())),
                             Qt::AlignHCenter | Qt::AlignTop | Qt::TextSingleLine, row.rangeText);
        }
    }
    else
    {
        // 失败：只显示未知天气图标 + 「天气不可用」，不显示任何上次缓存的数据
        if (!m_currentIcon.isNull())
        {
            painter.drawPixmap(layout.iconRect, m_currentIcon);
        }
        else
        {
            drawWeatherGlyph(painter, layout.iconRect, weatherUnknownIconName(), text);
        }
        painter.setPen(text);
        painter.setFont(m_bodyFont);
        painter.drawText(layout.temperatureRect,
                         Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, m_conditionText);
        painter.setFont(m_hintFont);
        const QString hint =
            (m_userDeclined || (m_systemLocation != nullptr && m_systemLocation->isDenied()))
                ? tr("点击图标重新申请定位")
                : tr("正在获取天气数据…");
        painter.drawText(layout.conditionRect, Qt::AlignLeft | Qt::AlignTop | Qt::TextSingleLine,
                         hint);
    }

    // 底部署名：固定显示，右侧对齐（契约 §8 要求）
    painter.setFont(m_hintFont);
    painter.setPen(dimmedColor(text, 0.8));
    painter.drawText(layout.attributionRect, Qt::AlignRight | Qt::AlignVCenter | Qt::TextSingleLine,
                     weatherAttributionText());
    if (!m_statusText.isEmpty())
    {
        painter.setPen(text);
        const qint32 statusWidth = layout.attributionRect.width() * 2 / 3;
        painter.drawText(QRect(line.left(), layout.attributionRect.top(), statusWidth,
                               layout.attributionRect.height()),
                         Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, m_statusText);
    }
}
}  // namespace my_dock::widgets
